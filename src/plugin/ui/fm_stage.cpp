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

// ---- THE STAGE -------------------------------------------------------------------------------------------------------

Knob* FmStage::addKnob(ParamId id, const char* label) {
	auto knob = paramKnob(bridge_, registry_, descFor(id), label, notifier_);
	knob->setFaceDiameter(kFace);
	Knob* raw = knob.get();
	addChild(raw);
	knobs_.push_back(std::move(knob));
	params_.push_back(id);
	return raw;
}

FmStage::FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier) : bridge_(bridge), registry_(registry), notifier_(notifier) {
	const auto u = [](ParamId id, uint32_t by) { return static_cast<ParamId>(static_cast<uint32_t>(id) + by); };
	static constexpr const char* kOscLabels[8] = { "Sine", "Triangle", "Saw", "Square", "Coarse", "Fine", "Level", "Phase" };
	for (int osc = 0; osc < 2; ++osc) {
		const ParamId first = osc == 0 ? ParamId::FmASine : ParamId::FmBSine;
		pictures_[static_cast<size_t>(osc)] = std::make_unique<FmWavePicture>(bridge, registry, first);
		addChild(pictures_[static_cast<size_t>(osc)].get());
		for (uint32_t i = 0; i < 8; ++i) {
			(osc == 0 ? a_ : b_)[i] = addKnob(u(first, i), kOscLabels[i]);
		}
	}
	noiseSub_[0] = addKnob(ParamId::FmNoiseColor, "Noise Color");
	noiseSub_[1] = addKnob(ParamId::FmNoiseLevel, "Noise Level");
	noiseSub_[2] = addKnob(ParamId::FmSubLevel, "Sub Level");
	subOctave_ = std::make_unique<SegmentedControl>(bridge, registry, *descFor(ParamId::FmSubOctave),
	                                                std::span<const char* const>(kFmSubOctaveNames), notifier);
	addChild(subOctave_.get());
	params_.push_back(ParamId::FmSubOctave);
	routing_[0] = addKnob(ParamId::FmFromB, "B > A FM");
	routing_[1] = addKnob(ParamId::FmAmFromB, "B > A AM");
	routing_[2] = addKnob(ParamId::FmRingFromB, "B > A Ring");
	routing_[3] = addKnob(ParamId::FmMaster, "Master");
	routing_[4] = addKnob(ParamId::FmFromNoise, "Noise FM");
	routing_[5] = addKnob(ParamId::FmFromSub, "Sub FM");
	routing_[6] = addKnob(ParamId::FmWidth, "Width");
}

FmStage::~FmStage() = default;

void FmStage::setModulation(ModState* state, EditHistory* history) {
	for (std::unique_ptr<Knob>& knob : knobs_) {
		knob->setModulation(state, history);
	}
}

void FmStage::layoutKnobRow(const visage::Bounds& panel, float top, std::vector<visage::Frame*> cells, float pad) {
	const float inner = panel.width() - 2.0f * pad;
	const float each = inner / 4.0f;
	for (size_t i = 0; i < cells.size(); ++i) {
		visage::Frame* cell = cells[i];
		if (cell == nullptr) {
			continue;
		}
		cell->setBounds(panel.x() + pad + static_cast<float>(i) * each, top, each, Knob::columnHeight(knobs_.empty() ? kFace : knobs_.front()->faceDiameter()));
	}
}

void FmStage::resized() {
	const float w = width();
	const float h = height();
	// TWO LAYOUTS, by the room the editor gives the stage: four panels in a grid where it is wide, and where it is narrow (the editor's own Explore slot is about 375 px) three panels stacked
	// in one column, Noise, Sub and Routing sharing one, with smaller faces and the wave pictures in the panels' title strips.
	compact_ = w < 700.0f;
	const float face = compact_ ? kCompactFace : kFace;
	for (std::unique_ptr<Knob>& knob : knobs_) {
		knob->setFaceDiameter(face);
	}
	const float rowHeight = Knob::columnHeight(face);
	if (compact_) {
		panelCount_ = 3;
		panels_[2].title = "Mix and routing";
		const float pad = kCompactPad;
		const float pw = w - 2.0f * pad;
		const float gap = 6.0f;
		const float oscHeight = kCompactTitle + 2.0f * rowHeight + 6.0f;
		const float mixHeight = std::max(h - 2.0f * pad - 2.0f * gap - 2.0f * oscHeight, kCompactTitle + 3.0f * rowHeight + 40.0f);
		panels_[0].bounds = { pad, pad, pw, oscHeight };
		panels_[1].bounds = { pad, pad + oscHeight + gap, pw, oscHeight };
		panels_[2].bounds = { pad, pad + 2.0f * (oscHeight + gap), pw, mixHeight };
		for (size_t osc = 0; osc < 2; ++osc) {
			const visage::Bounds& p = panels_[osc].bounds;
			// the stage rail's collapse corner sits at the stage's top right: the picture stops short of it
			pictures_[osc]->setBounds(p.x() + 70.0f, p.y() + 3.0f, p.width() - 70.0f - kCompactPad - kCornerKeepOut, kCompactTitle - 6.0f);
			const float top = p.y() + kCompactTitle;
			const auto& k = osc == 0 ? a_ : b_;
			layoutKnobRow(p, top, { k[0], k[1], k[2], k[3] }, kCompactPad);
			layoutKnobRow(p, top + rowHeight, { k[4], k[5], k[6], k[7] }, kCompactPad);
		}
		const visage::Bounds& p = panels_[2].bounds;
		float top = p.y() + kCompactTitle;
		layoutKnobRow(p, top, { noiseSub_[0], noiseSub_[1], noiseSub_[2], routing_[3] }, kCompactPad);
		top += rowHeight;
		// THE SUB'S OCTAVE across the panel, named by the draw under it.
		subOctave_->setBounds(p.x() + kCompactPad, top + 2.0f, p.width() - 2.0f * kCompactPad, 22.0f);
		top += 36.0f;
		layoutKnobRow(p, top, { routing_[0], routing_[1], routing_[2], routing_[6] }, kCompactPad);
		layoutKnobRow(p, top + rowHeight, { routing_[4], routing_[5], nullptr, nullptr }, kCompactPad);
		return;
	}
	panelCount_ = 4;
	panels_[2].title = "Noise and Sub";
	const float pw = (w - 2.0f * kPad - kGap) * 0.5f;
	const float ph = (h - 2.0f * kPad - kGap) * 0.5f;
	for (size_t i = 0; i < 4; ++i) {
		panels_[i].bounds = { kPad + static_cast<float>(i % 2) * (pw + kGap), kPad + static_cast<float>(i / 2) * (ph + kGap), pw, ph };
	}
	for (size_t osc = 0; osc < 2; ++osc) {
		const visage::Bounds& p = panels_[osc].bounds;
		pictures_[osc]->setBounds(p.x() + kPad, p.y() + kTitleHeight, p.width() - 2.0f * kPad, kPictureHeight);
		const float top = p.y() + kTitleHeight + kPictureHeight + 8.0f;
		const auto& k = osc == 0 ? a_ : b_;
		layoutKnobRow(p, top, { k[0], k[1], k[2], k[3] }, kPad);
		layoutKnobRow(p, top + rowHeight + 4.0f, { k[4], k[5], k[6], k[7] }, kPad);
	}
	{
		const visage::Bounds& p = panels_[2].bounds;
		const float top = p.y() + kTitleHeight + 8.0f;
		layoutKnobRow(p, top, { noiseSub_[0], noiseSub_[1], noiseSub_[2], nullptr }, kPad);
		// THE SUB'S OCTAVE, a segmented control two cells wide (its three names do not fit one), under the knobs and named by the panel's draw.
		const float each = (p.width() - 2.0f * kPad) / 4.0f;
		subOctave_->setBounds(p.x() + kPad, top + rowHeight + 18.0f, 2.0f * each, 26.0f);
	}
	{
		const visage::Bounds& p = panels_[3].bounds;
		const float top = p.y() + kTitleHeight + 8.0f;
		layoutKnobRow(p, top, { routing_[0], routing_[1], routing_[2], routing_[3] }, kPad);
		layoutKnobRow(p, top + rowHeight + 4.0f, { routing_[4], routing_[5], routing_[6], nullptr }, kPad);
	}
}

Knob* FmStage::knobForTest(ParamId id) const {
	// params_ lists a control per entry in the order they were made; the knobs are every entry but the sub octave's segmented control.
	size_t knob = 0;
	for (const ParamId p : params_) {
		if (p == ParamId::FmSubOctave) {
			continue;
		}
		if (p == id) {
			return knobs_[knob].get();
		}
		++knob;
	}
	return nullptr;
}

std::vector<visage::Bounds> FmStage::controlBoundsForTest() const {
	std::vector<visage::Bounds> out;
	for (const std::unique_ptr<Knob>& knob : knobs_) {
		out.push_back(knob->bounds());
	}
	out.push_back(subOctave_->bounds());
	return out;
}

void FmStage::draw(visage::Canvas& canvas) {
	// THE SUB OCTAVE'S NAME, on the line under its control, as a knob's caption sits under its face.
	const visage::Bounds octave = subOctave_->bounds();
	for (size_t i = 0; i < panelCount_; ++i) {
		const Panel& panel = panels_[i];
		canvas.setColor(kSurface);
		canvas.roundedRectangle(panel.bounds.x(), panel.bounds.y(), panel.bounds.width(), panel.bounds.height(), kCornerRadius);
		canvas.setColor(kLine);
		canvas.roundedRectangleBorder(panel.bounds.x(), panel.bounds.y(), panel.bounds.width(), panel.bounds.height(), kCornerRadius, 1.0f);
		const visage::Font& face = font(kKnobLabelSize);
		canvas.setColor(kMuted);
		drawTracked(canvas, upper(panel.title), face, kKnobLabelTracking, panel.bounds.x() + kPad, panel.bounds.y() + 6.0f, Knob::kLabelHeight);
	}
	{
		const visage::Font& face = font(kKnobLabelSize);
		canvas.setColor(kMuted);
		const std::string caption = upper("Sub Octave");
		const float w = trackedWidth(face, caption, kKnobLabelTracking);
		drawTracked(canvas, caption, face, kKnobLabelTracking, octave.x() + (octave.width() - w) * 0.5f, octave.bottom() + Knob::kGap, Knob::kLabelHeight);
	}
}

} // namespace feathers::ui