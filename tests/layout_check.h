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

#pragma once

#include "plugin/ui/controls.h"
#include "plugin/ui/fader_pill.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_box.h"

#include <string>
#include <utility>
#include <vector>
#include <visage/ui.h>

// THE CLIPPING CHECK OF docs/design/device-ui.md, for any card or window: walks the widget tree and returns what is wrong, one line each.
// Every frame lies inside its parent; no two elements overlap (an element is a control face, or a frame with nothing shown inside it);
// every knob's, pill's, box's and segment's text fits.

namespace layout_check {

/// Pairs where the first is drawn on the second by design.
using Stacked = std::vector<std::pair<const visage::Frame*, const visage::Frame*>>;

inline std::string textFault(const visage::Frame& frame) {
	namespace ui = feathers::ui;
	const auto wide = [](const std::string& text, float size) { return ui::textWidth(text, ui::font(size)); };
	auto* f = const_cast<visage::Frame*>(&frame); // some readers are not const
	if (auto* knob = dynamic_cast<ui::Knob*>(f)) {
		return knob->captionCut() || wide(knob->printedText(), ui::kKnobReadoutSize) > knob->width() ? knob->drawnCaption() : "";
	}
	if (auto* pill = dynamic_cast<ui::FaderPill*>(f)) {
		return pill->captionFits() ? "" : pill->caption();
	}
	if (auto* box = dynamic_cast<ui::ValueBox*>(f)) {
		const auto face = box->labelFaceAt({ 1.0f, 1.0f });
		const float number = wide(box->readout(), ui::kKnobReadoutSize);
		const float label = wide(box->label(), ui::kKnobLabelSize);
		const float need = box->isCompact() ? number + label + 2.0f * ui::ValueBox::kCompactPadX : std::max(number, label);
		return (face && face->cut) || need > box->width() ? box->label() + " " + box->readout() : "";
	}
	if (auto* segments = dynamic_cast<ui::SegmentedControl*>(f)) {
		return segments->labelsFit() ? "" : "segments";
	}
	return "";
}

/// `drawn` is text the root paints itself (headings), which nothing may cover.
inline std::vector<std::string> faults(visage::Frame& root, const Stacked& stacked = {}, const std::vector<visage::Bounds>& drawn = {}) {
	std::vector<std::string> out;
	std::vector<std::pair<const visage::Frame*, visage::Bounds>> elements;
	for (const visage::Bounds& d : drawn) {
		elements.push_back({ nullptr, d });
	}
	const auto say = [](const visage::Bounds& b) {
		return "[" + std::to_string(static_cast<int>(b.x())) + "," + std::to_string(static_cast<int>(b.y())) + " "
		       + std::to_string(static_cast<int>(b.width())) + "x" + std::to_string(static_cast<int>(b.height())) + "]";
	};
	const auto walk = [&](const auto& self, visage::Frame& parent) -> void {
		for (visage::Frame* f : parent.children()) {
			if (!f->isVisible()) {
				continue;
			}
			const visage::Point p = f->positionInWindow() - root.positionInWindow();
			const visage::Bounds at { p.x, p.y, f->width(), f->height() };
			if (f->width() <= 0.0f || f->height() <= 0.0f || f->x() < -0.5f || f->y() < -0.5f || f->right() > parent.width() + 0.5f
			    || f->bottom() > parent.height() + 0.5f) {
				out.push_back("outside its parent " + say(at) + " " + textFault(*f));
			}
			bool shownInside = false;
			for (const visage::Frame* c : f->children()) {
				shownInside = shownInside || c->isVisible();
			}
			if (dynamic_cast<feathers::ui::ControlFace*>(f) == nullptr && shownInside) {
				self(self, *f);
				continue;
			}
			elements.push_back({ f, at });
			if (const std::string text = textFault(*f); !text.empty()) {
				out.push_back("text does not fit " + say(at) + " " + text);
			}
		}
	};
	walk(walk, root);
	for (size_t i = 0; i < elements.size(); ++i) {
		const visage::Bounds& a = elements[i].second;
		for (size_t j = i + 1; j < elements.size(); ++j) {
			const visage::Bounds& b = elements[j].second;
			const bool apart = a.right() <= b.x() + 0.5f || b.right() <= a.x() + 0.5f || a.bottom() <= b.y() + 0.5f || b.bottom() <= a.y() + 0.5f;
			bool meant = false;
			for (const auto& [over, under] : stacked) {
				meant = meant || (elements[i].first == over && elements[j].first == under) || (elements[i].first == under && elements[j].first == over);
			}
			if (!apart && !meant) {
				out.push_back("overlap " + say(a) + " " + say(b));
			}
		}
	}
	return out;
}

} // namespace layout_check
