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
#include "plugin/ui/param_knob.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {

/// THE SCOPE'S GROUND (the wave display's own), so the pictures read as the same family.
constexpr uint32_t kScopeGround = 0xff030509;
constexpr float kCornerRadius = 6.0f;
constexpr float kTitleHeight = 22.0f;
constexpr float kPictureHeight = 44.0f;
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

const ParamDesc* descFor(ParamId id) { return findParam(static_cast<clap_id>(id)); }

} // namespace

// ---- THE WAVE PICTURE ------------------------------------------------------------------------------------------------

FmWavePicture::FmWavePicture(ParamBridge& bridge, WidgetRegistry& registry, ParamId firstShape) : bridge_(bridge), first_(firstShape) {
	warmShapeTables();
	for (uint32_t i = 0; i < 4; ++i) {
		watches_.push_back(registry.watchToken(static_cast<clap_id>(static_cast<uint32_t>(first_) + i), this));
	}
}

ShapesMix FmWavePicture::mix() const {
	const auto at = [&](uint32_t i) { return static_cast<float>(bridge_.value(static_cast<clap_id>(static_cast<uint32_t>(first_) + i))); };
	return { at(0), at(1), at(2), at(3) };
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

/// A SLOT'S PARAMETERS, as the engine names them: the four shapes, coarse, fine, level, start phase and colour (in the stage's order), the octave and the kind.
struct SlotIds {
	ParamId kind;
	std::array<ParamId, 9> knob;
	ParamId octave;
};

constexpr ParamId plus(ParamId id, uint32_t by) { return static_cast<ParamId>(static_cast<uint32_t>(id) + by); }

SlotIds idsOf(int slot) {
	switch (slot) {
	case 0:
		return { ParamId::FmAKind, { plus(ParamId::FmASine, 0), plus(ParamId::FmASine, 1), plus(ParamId::FmASine, 2), plus(ParamId::FmASine, 3), plus(ParamId::FmASine, 4), plus(ParamId::FmASine, 5), plus(ParamId::FmASine, 6), plus(ParamId::FmASine, 7), ParamId::FmAColor }, ParamId::FmAOctave };
	case 1:
		return { ParamId::FmBKind, { plus(ParamId::FmBSine, 0), plus(ParamId::FmBSine, 1), plus(ParamId::FmBSine, 2), plus(ParamId::FmBSine, 3), plus(ParamId::FmBSine, 4), plus(ParamId::FmBSine, 5), plus(ParamId::FmBSine, 6), plus(ParamId::FmBSine, 7), ParamId::FmBColor }, ParamId::FmBOctave };
	case 2:
		return { ParamId::FmCKind, { ParamId::FmCSine, ParamId::FmCTriangle, ParamId::FmCSaw, ParamId::FmCSquare, ParamId::FmCCoarse, ParamId::FmCFine, ParamId::FmNoiseLevel, ParamId::FmCPhase, ParamId::FmNoiseColor }, ParamId::FmCOctave };
	default:
		return { ParamId::FmDKind, { ParamId::FmDSine, ParamId::FmDTriangle, ParamId::FmDSaw, ParamId::FmDSquare, ParamId::FmDCoarse, ParamId::FmDFine, ParamId::FmSubLevel, ParamId::FmDPhase, ParamId::FmDColor }, ParamId::FmSubOctave };
	}
}

/// THE SIX ROUTES, receiver and source slot and the FM, AM and ring amounts of each, in the order the matrix draws them.
struct RouteIds {
	int to;
	int from;
	std::array<ParamId, 3> id;
};
const std::array<RouteIds, 6> kRoutes { {
    { 0, 1, { ParamId::FmFromB, ParamId::FmAmFromB, ParamId::FmRingFromB } },
    { 0, 2, { ParamId::FmFromNoise, ParamId::FmAFromCAM, ParamId::FmAFromCRing } },
    { 0, 3, { ParamId::FmFromSub, ParamId::FmAFromDAM, ParamId::FmAFromDRing } },
    { 1, 2, { ParamId::FmBFromCFM, ParamId::FmBFromCAM, ParamId::FmBFromCRing } },
    { 1, 3, { ParamId::FmBFromDFM, ParamId::FmBFromDAM, ParamId::FmBFromDRing } },
    { 2, 3, { ParamId::FmCFromDFM, ParamId::FmCFromDAM, ParamId::FmCFromDRing } },
} };

constexpr char kSlotLetter[4] = { 'A', 'B', 'C', 'D' };
constexpr int kOff = 0;
constexpr int kBasic = 1;
constexpr int kNoise = 2;
constexpr int kSub = 3;

} // namespace

Knob* FmStage::addKnob(ParamId id, const std::string& label) {
	labels_.push_back(label);
	auto knob = paramKnob(bridge_, registry_, descFor(id), labels_.back().c_str(), notifier_);
	knob->setFaceDiameter(kFace);
	Knob* raw = knob.get();
	addChild(raw);
	knobs_.push_back(std::move(knob));
	params_.push_back(id);
	frames_.push_back(raw);
	return raw;
}

SegmentedControl* FmStage::addSegmented(ParamId id, std::span<const char* const> names) {
	auto seg = std::make_unique<SegmentedControl>(bridge_, registry_, *descFor(id), names, notifier_);
	SegmentedControl* raw = seg.get();
	addChild(raw);
	segments_.push_back(std::move(seg));
	params_.push_back(id);
	frames_.push_back(raw);
	return raw;
}

FmStage::FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier) : bridge_(bridge), registry_(registry), notifier_(notifier) {
	static constexpr const char* kKnobLabels[9] = { "Sine", "Triangle", "Saw", "Square", "Coarse", "Fine", "Level", "Phase", "Color" };
	for (int s = 0; s < 4; ++s) {
		const SlotIds ids = idsOf(s);
		Slot& slot = slot_[static_cast<size_t>(s)];
		slot.kindId = ids.kind;
		controls_.push_back(std::make_unique<ParamControl>(bridge, descFor(ids.kind)));
		boxes_.push_back(std::make_unique<ValueBox>(*controls_.back(), ""));
		slot.kind = boxes_.back().get();
		slot.kind->setCompact(true);
		slot.kind->onValueChanged([this] { update(); });
		watches_.push_back(registry.watchToken(static_cast<clap_id>(ids.kind), slot.kind));
		addChild(slot.kind);
		params_.push_back(ids.kind);
		frames_.push_back(slot.kind);
		for (size_t i = 0; i < kSlotKnobs; ++i) {
			slot.knob[i] = addKnob(ids.knob[i], kKnobLabels[i]);
		}
		slot.octave = addSegmented(ids.octave, std::span<const char* const>(kFmSubOctaveNames));
		pictures_[static_cast<size_t>(s)] = std::make_unique<FmWavePicture>(bridge, registry, ids.knob[0]);
		addChild(pictures_[static_cast<size_t>(s)].get());
	}
	static constexpr const char* kAmount[3] = { "FM", "AM", "Ring" };
	for (const RouteIds& route : kRoutes) {
		for (int which = 0; which < 3; ++which) {
			const std::string label = std::string(1, kSlotLetter[route.from]) + ">" + kSlotLetter[route.to] + " " + kAmount[which];
			Cell cell;
			cell.knob = addKnob(route.id[static_cast<size_t>(which)], label);
			cell.to = route.to;
			cell.from = route.from;
			cell.which = which;
			cell.fullLabel = labels_.back().c_str();
			// THE NARROW STAGE'S SEVEN COLUMNS cannot say "Ring": ring modulation is "RM" there
			labels_.push_back(std::string(1, kSlotLetter[route.from]) + ">" + kSlotLetter[route.to] + " " + (which == 2 ? "RM" : kAmount[which]));
			cell.shortLabel = labels_.back().c_str();
			cells_.push_back(cell);
		}
	}
	master_ = addKnob(ParamId::FmMaster, "Master");
	width_ = addKnob(ParamId::FmWidth, "Width");
	snap_ = addSegmented(ParamId::FmSnapRatios, std::span<const char* const>(kFmSnapNames));
	tabs_[0] = std::make_unique<FmTabs>("A", "C");
	tabs_[1] = std::make_unique<FmTabs>("B", "D");
	for (int card = 0; card < 2; ++card) {
		addChild(tabs_[static_cast<size_t>(card)].get());
		tabs_[static_cast<size_t>(card)]->onChange([this, card](int tab) {
			tab_[static_cast<size_t>(card)] = tab;
			layoutAll();
		});
	}
}

FmStage::~FmStage() = default;

void FmStage::setModulation(ModState* state, EditHistory* history) {
	for (std::unique_ptr<Knob>& knob : knobs_) {
		knob->setModulation(state, history);
	}
}

int FmStage::kindOf(int slot) const {
	return std::clamp(static_cast<int>(std::lround(bridge_.value(static_cast<clap_id>(slot_[static_cast<size_t>(slot)].kindId)))), 0, 3);
}

uint32_t FmStage::signature() const {
	uint32_t out = 0;
	for (int s = 0; s < 4; ++s) {
		out |= static_cast<uint32_t>(kindOf(s)) << (2 * s);
	}
	out |= static_cast<uint32_t>(tab_[0]) << 8;
	out |= static_cast<uint32_t>(tab_[1]) << 9;
	return out;
}

void FmStage::update() {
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
		picture->setVisible(false);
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
	tabs_[0]->setSelected(tab_[0]);
	tabs_[1]->setSelected(tab_[1]);
	layoutCard(0, cardBounds_[0]);
	layoutCard(1, cardBounds_[1]);
	layoutMatrix(matrixBounds_);
	laidSignature_ = signature();
	redraw();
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
	float right = p.right() - inner;
	if (p.y() < kCornerKeepOut && p.right() > width() - kCornerKeepOut - 4.0f) {
		right -= kCornerKeepOut; // the stage rail's collapse corner
	}
	const float kindX = p.x() + inner + kTabsWidth + 8.0f;
	const float kindWidth = compact_ ? std::min(110.0f, right - kindX) : right - kindX;
	place(slot.kind, kindX, top, kindWidth, kHeaderHeight);
	const float x0 = p.x() + inner;
	const float each = std::floor((p.width() - 2.0f * inner) / 4.0f);
	float y = top + kHeaderHeight + (compact_ ? 4.0f : 8.0f);
	const auto cell = [&](Knob* knob, int column, float rowY) { place(knob, x0 + static_cast<float>(column) * each, rowY, each, rowHeight); };
	if (kind == kBasic) {
		FmWavePicture& picture = *pictures_[static_cast<size_t>(s)];
		if (compact_) {
			const float picX = kindX + kindWidth + 8.0f;
			place(&picture, picX, top + 3.0f, std::max(20.0f, right - picX), kHeaderHeight - 6.0f);
		}
		else {
			place(&picture, x0, y, p.width() - 2.0f * inner, kPictureHeight);
			y += kPictureHeight + 8.0f;
		}
		for (int i = 0; i < 4; ++i) {
			cell(slot.knob[static_cast<size_t>(i)], i, y);
			cell(slot.knob[static_cast<size_t>(4 + i)], i, y + rowHeight + (compact_ ? 0.0f : 4.0f));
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

Knob* FmStage::knobForTest(ParamId id) const {
	for (size_t i = 0; i < params_.size(); ++i) {
		if (params_[i] == id) {
			return dynamic_cast<Knob*>(frames_[i]);
		}
	}
	return nullptr;
}

std::vector<ParamId> FmStage::visibleParamsForTest() const {
	std::vector<ParamId> out;
	for (size_t i = 0; i < params_.size(); ++i) {
		if (frames_[i]->isVisible()) {
			out.push_back(params_[i]);
		}
	}
	return out;
}

std::vector<visage::Bounds> FmStage::visibleBoundsForTest() const {
	std::vector<visage::Bounds> out;
	for (size_t i = 0; i < params_.size(); ++i) {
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
