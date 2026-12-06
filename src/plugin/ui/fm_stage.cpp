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
constexpr float kHeaderHeight = 22.0f;
constexpr float kTabsWidth = 56.0f;
constexpr float kBorder = 1.0f;

/// THE SEGMENTED CONTROL'S OWN PANEL (a line, then the fill inside it), so the tabs sit in the same family.
void drawPanel(visage::Canvas& canvas, float w, float h, uint32_t fill) {
	canvas.setColor(kLine);
	canvas.fill(0.0f, 0.0f, w, h);
	canvas.setColor(fill);
	canvas.fill(kBorder, kBorder, w - 2.0f * kBorder, h - 2.0f * kBorder);
}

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

// ---- THE TABS --------------------------------------------------------------------------------------------------------

FmTabs::FmTabs(const char* first, const char* second) : names_ { first, second } {
	onMouseDown() = [this](const visage::MouseEvent& e) {
		const int tab = tabAt(e.position);
		if (tab < 0 || tab == selected_) {
			return;
		}
		setSelected(tab);
		if (changed_) {
			changed_(tab);
		}
	};
}

int FmTabs::tabAt(visage::Point position) const {
	if (position.x < 0.0f || position.x >= width() || position.y < 0.0f || position.y >= height()) {
		return -1;
	}
	return position.x < width() * 0.5f ? 0 : 1;
}

void FmTabs::setSelected(int index) {
	selected_ = std::clamp(index, 0, 1);
	redraw();
}

void FmTabs::draw(visage::Canvas& canvas) {
	const float w = width();
	const float h = height();
	drawPanel(canvas, w, h, kVoid);
	const float each = w * 0.5f;
	const visage::Font& face = font(kControlSize);
	for (int i = 0; i < 2; ++i) {
		const float x = static_cast<float>(i) * each;
		const bool on = i == selected_;
		if (on) {
			canvas.setColor(kSurfaceRaised);
			canvas.fill(x + kBorder, kBorder, each - 2.0f * kBorder, h - 2.0f * kBorder);
		}
		canvas.setColor(on ? kInk : kMuted);
		const float textWidth = trackedWidth(face, names_[static_cast<size_t>(i)], kControlTracking);
		drawTracked(canvas, names_[static_cast<size_t>(i)], face, kControlTracking, x + (each - textWidth) * 0.5f, 0.0f, h);
	}
}

// ---- THE STAGE -------------------------------------------------------------------------------------------------------

namespace {

constexpr std::array<fmsource::Param, 9> kSlotKnobParams { fmsource::Param::Sine, fmsource::Param::Triangle, fmsource::Param::Saw, fmsource::Param::Square, fmsource::Param::Coarse,
	                                                         fmsource::Param::Fine, fmsource::Param::Level, fmsource::Param::Phase, fmsource::Param::Color };
constexpr const char* kKnobLabels[9] = { "Sine", "Triangle", "Saw", "Square", "Coarse", "Fine", "Level", "Phase", "Color" };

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

FmStage::FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier) : bridge_(bridge), registry_(registry), notifier_(notifier), headHost_(bridge) {
	tabs_[0] = std::make_unique<FmTabs>("A", "C");
	tabs_[1] = std::make_unique<FmTabs>("B", "D");
	for (int card = 0; card < 2; ++card) {
		addChild(tabs_[static_cast<size_t>(card)].get());
		tabs_[static_cast<size_t>(card)]->onChange([this, card](int tab) {
			tab_[static_cast<size_t>(card)] = tab;
			layoutAll();
		});
	}
	viewTabs_ = std::make_unique<FmTabs>("Sound", "Lanes");
	addChild(viewTabs_.get());
	viewTabs_->onChange([this](int view) { setView(view); });
	build();
}

FmStage::~FmStage() { tearDown(); }

void FmStage::setView(int view) {
	view_ = std::clamp(view, 0, 1);
	viewTabs_->setSelected(view_);
	layoutAll();
}

void FmStage::selectViewForTest(int view) { setView(view); }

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
	if (record.length(kLaneChain) == 0) {
		return 0;
	}
	const DeviceInstanceId head = record.deviceAt(kLaneChain, 0);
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
	const rack::ChainRecord& record = bridge_.chainRecord();
	builtStructure_ = structure();
	++rebuilds_;
	if (builtStructure_ == 0) {
		return;
	}
	head_ = record.deviceAt(kLaneChain, 0);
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
			slot.knob[i] = addKnob(control(kSlotKnobParams[i]), keyOf(kSlotKnobParams[i]), kKnobLabels[i], &laneMod_[lane]);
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
	out |= static_cast<uint32_t>(tab_[0]) << 8;
	out |= static_cast<uint32_t>(tab_[1]) << 9;
	out |= static_cast<uint32_t>(seated_) << 10;
	out |= static_cast<uint32_t>(view_) << 11;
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

void FmStage::selectTabForTest(int card, int tab) {
	tab_[static_cast<size_t>(card)] = tab;
	tabs_[static_cast<size_t>(card)]->setSelected(tab);
	layoutAll();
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
	// TWO LAYOUTS, by the room the editor gives the stage: two cards side by side with the matrix below where it is wide, and where it is narrow (the editor's own
	// Explore slot is about 375 px) the cards stacked, smaller faces, the wave in the card's header row and the matrix in rows of seven.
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
	if (compact_) {
		const float pad = kCompactPad;
		const float gap = 6.0f;
		const float cardHeight = 4.0f + kHeaderHeight + 4.0f + 2.0f * rowHeight + 6.0f;
		const float matrixHeight = std::max(h - 2.0f * pad - 2.0f * gap - 2.0f * cardHeight, 18.0f + 3.0f * rowHeight + 6.0f);
		cardBounds_[0] = { pad, pad, w - 2.0f * pad, cardHeight };
		cardBounds_[1] = { pad, pad + cardHeight + gap, w - 2.0f * pad, cardHeight };
		matrixBounds_ = { pad, pad + 2.0f * (cardHeight + gap), w - 2.0f * pad, matrixHeight };
	}
	else {
		const float cardWidth = (w - 2.0f * kPad - kGap) * 0.5f;
		const float matrixHeight = kTitleHeight + 8.0f + 2.0f * rowHeight + 4.0f + 10.0f;
		const float cardHeight = h - 2.0f * kPad - kGap - matrixHeight;
		cardBounds_[0] = { kPad, kPad, cardWidth, cardHeight };
		cardBounds_[1] = { kPad + cardWidth + kGap, kPad, cardWidth, cardHeight };
		matrixBounds_ = { kPad, kPad + cardHeight + kGap, w - 2.0f * kPad, matrixHeight };
	}
	if (view_ == 1 && seated_) {
		// THE LANES VIEW: the matrix panel shrinks to the bar that holds the view switch, and the two cards take the room it leaves.
		const float bar = 30.0f;
		const float gap = compact_ ? 6.0f : kGap;
		const float top = cardBounds_[0].y();
		matrixBounds_ = { matrixBounds_.x(), matrixBounds_.bottom() - bar, matrixBounds_.width(), bar };
		const float room = matrixBounds_.y() - gap - top;
		if (compact_) {
			const float each = std::floor((room - gap) * 0.5f);
			cardBounds_[0] = { cardBounds_[0].x(), top, cardBounds_[0].width(), each };
			cardBounds_[1] = { cardBounds_[1].x(), top + each + gap, cardBounds_[1].width(), each };
		}
		else {
			cardBounds_[0] = { cardBounds_[0].x(), top, cardBounds_[0].width(), room };
			cardBounds_[1] = { cardBounds_[1].x(), top, cardBounds_[1].width(), room };
		}
	}
	tabs_[0]->setSelected(tab_[0]);
	tabs_[1]->setSelected(tab_[1]);
	tabs_[0]->setVisible(seated_);
	tabs_[1]->setVisible(seated_);
	viewTabs_->setVisible(seated_);
	if (seated_) {
		const float inner = compact_ ? kCompactPad : kPad;
		const float barY = view_ == 1 ? matrixBounds_.y() + 4.0f : matrixBounds_.y() + (compact_ ? 1.0f : 4.0f);
		viewTabs_->setBounds(matrixBounds_.right() - inner - 130.0f, barY, 130.0f, 20.0f);
		viewTabs_->setSelected(view_);
		if (view_ == 1) {
			layoutLanes();
		}
		else {
			layoutCard(0, cardBounds_[0]);
			layoutCard(1, cardBounds_[1]);
			layoutMatrix(matrixBounds_);
		}
	}
	laidSignature_ = signature();
	redraw();
}

void FmStage::layoutLanes() {
	const float inner = compact_ ? kCompactPad : 10.0f;
	for (int card = 0; card < 2; ++card) {
		const visage::Bounds& p = cardBounds_[static_cast<size_t>(card)];
		const int s = shownSlotForTest(card);
		const float top = p.y() + (compact_ ? 4.0f : 6.0f);
		place(tabs_[static_cast<size_t>(card)].get(), p.x() + inner, top, kTabsWidth, kHeaderHeight);
		captions_.push_back({ { p.x() + inner + kTabsWidth + 8.0f, top, 160.0f, kHeaderHeight }, std::string("Lane ") + kSlotLetter[s] + ": the source, then what it goes through" });
		std::unique_ptr<ChainColumn>& column = columns_[static_cast<size_t>(s)];
		if (column == nullptr && laneHost_[static_cast<size_t>(s)] != nullptr && mod_ != nullptr && history_ != nullptr) {
			column = std::make_unique<ChainColumn>(*laneHost_[static_cast<size_t>(s)], registry_, laneMod_[static_cast<size_t>(s)], *history_, notifier_);
			column->setHorizontal(true);
			addChild(column.get());
		}
		if (column != nullptr) {
			place(column.get(), p.x() + 2.0f, top + kHeaderHeight + 4.0f, p.width() - 4.0f, p.bottom() - (top + kHeaderHeight + 6.0f));
		}
	}
}

void FmStage::layoutCard(int card, const visage::Bounds& p) {
	const int s = shownSlotForTest(card);
	Slot& slot = slot_[static_cast<size_t>(s)];
	const int kind = kindOf(s);
	const float face = compact_ ? kCompactFace : kFace;
	const float rowHeight = Knob::columnHeight(face);
	const float inner = compact_ ? kCompactPad : 10.0f;
	const float top = p.y() + (compact_ ? 4.0f : 6.0f);
	place(tabs_[static_cast<size_t>(card)].get(), p.x() + inner, top, kTabsWidth, kHeaderHeight);
	const float x0 = p.x() + inner;
	if (!slot.present) {
		// A LANE WITH NO FM SOURCE has nothing to edit: say where one goes (the lane's own chain, in the rack's window).
		captions_.push_back({ { x0 + kTabsWidth + 8.0f, top, p.width() - 2.0f * inner - kTabsWidth - 8.0f, kHeaderHeight }, std::string("Lane ") + kSlotLetter[s] + " has no FM Source" });
		return;
	}
	float right = p.right() - inner;
	if (p.y() < kCornerKeepOut && p.right() > width() - kCornerKeepOut - 4.0f) {
		right -= kCornerKeepOut; // the stage rail's collapse corner
	}
	// THE SOURCE'S ON SWITCH, then its kind: a lane's source that is off collapses the cell to this header.
	const float chipX = p.x() + inner + kTabsWidth + 8.0f;
	const float chipWidth = 44.0f;
	place(slot.enabled, chipX, top, chipWidth, kHeaderHeight);
	const float kindX = chipX + chipWidth + 6.0f;
	const float kindWidth = compact_ ? std::min(110.0f, right - kindX) : right - kindX;
	place(slot.kind, kindX, top, kindWidth, kHeaderHeight);
	const float each = std::floor((p.width() - 2.0f * inner) / 4.0f);
	float y = top + kHeaderHeight + (compact_ ? 4.0f : 8.0f);
	const auto cell = [&](Knob* knob, int column, float rowY) { place(knob, x0 + static_cast<float>(column) * each, rowY, each, rowHeight); };
	if (kind == kBasic) {
		// THE CELL: the wave with its four shape handles on the plot, over one row of four (coarse, fine, level, start phase). No knob list.
		FmWavePicture& picture = *pictures_[static_cast<size_t>(s)];
		const float knobY = p.bottom() - rowHeight - (compact_ ? 6.0f : 8.0f);
		const float pictureHeight = std::max(30.0f, knobY - y - 6.0f);
		place(&picture, x0, y, p.width() - 2.0f * inner, pictureHeight);
		for (int i = 0; i < 4; ++i) {
			cell(slot.knob[static_cast<size_t>(4 + i)], i, knobY);
		}
	}
	else if (kind == kNoise) {
		cell(slot.knob[8], 0, y); // colour
		cell(slot.knob[6], 1, y); // level
	}
	else if (kind == kSub) {
		cell(slot.knob[6], 0, y); // level
		const float segHeight = 22.0f;
		const float segY = y + (face - segHeight) * 0.5f;
		place(slot.octave, x0 + each, segY, 3.0f * each - 4.0f, segHeight);
		captions_.push_back({ { x0 + each, segY, 3.0f * each - 4.0f, segHeight }, "Octave" });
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
	panel(cardBounds_[0]);
	panel(cardBounds_[1]);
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