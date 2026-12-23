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

#include "plugin/ui/terrain_cluster.h"

#include "plugin/ui/section_heading.h"

namespace feathers::ui {

namespace {
constexpr float kButtonW = 52.0f;
constexpr float kButtonH = 18.0f;
} // namespace

HistoryButton::HistoryButton(bool redo) : redo_(redo) {
	onMouseDown() = [this](const visage::MouseEvent&) { (void)press(); };
	installTooltipHover(*this, *this);
}

bool HistoryButton::press() {
	if (!available()) {
		return false;
	}
	redo_ ? history_->redo() : history_->undo();
	refresh();
	return true;
}

void HistoryButton::refresh() {
	if (available() != shown_) {
		redraw();
	}
}

const char* HistoryButton::tooltipAt(visage::Point) const {
	return redo_ ? "Do again the last thing undone" : "Take back the last change";
}

void HistoryButton::draw(visage::Canvas& canvas) {
	shown_ = available();
	canvas.setColor(withAlpha(kSurfaceRaised, 0.9f));
	canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 4.0f);
	canvas.setColor(withAlpha(kLine, shown_ ? 0.8f : 0.4f));
	canvas.roundedRectangleBorder(0.0f, 0.0f, width(), height(), 4.0f, 1.0f);
	canvas.setColor(shown_ ? kInk : kDisabled);
	canvas.text(redo_ ? "Redo" : "Undo", font(kKnobLabelSize), visage::Font::kCenter, 0.0f, 0.0f, width(), height());
}

TerrainCluster::TerrainCluster(Parts parts) : parts_(std::move(parts)) {
	setIgnoresMouseEvents(true, true); // the ground between the controls is nobody's: only they take a hand
	addChild(&undo_);
	addChild(&redo_);
	adopt();
}

void TerrainCluster::rebind(Parts parts) {
	std::vector<visage::Frame*> old { parts_.pad, parts_.rotate };
	old.insert(old.end(), parts_.place.begin(), parts_.place.end());
	for (const RowPart& p : parts_.verbs) {
		old.push_back(p.frame);
	}
	for (visage::Frame* f : old) {
		if (f != nullptr && f->parent() == this) {
			removeChild(f);
		}
	}
	parts_ = std::move(parts);
	adopt();
	resized();
}

void TerrainCluster::adopt() {
	if (parts_.pad != nullptr) {
		addChild(parts_.pad);
	}
	if (parts_.rotate != nullptr) {
		addChild(parts_.rotate); // after the pad, so it draws over the map it turns
	}
	for (visage::Frame* f : parts_.place) {
		if (f != nullptr) {
			addChild(f);
		}
	}
	for (const RowPart& p : parts_.verbs) {
		addChild(p.frame);
	}
}

void TerrainCluster::resized() {
	redo_.setBounds(width() - kButtonW, 0.0f, kButtonW, kButtonH);
	undo_.setBounds(width() - 2.0f * kButtonW - kGap, 0.0f, kButtonW, kButtonH);
	float y = kHeaderHeight;
	if (parts_.pad != nullptr) {
		parts_.pad->setBounds(0.0f, y, width(), parts_.padHeight);
	}
	if (parts_.rotate != nullptr) {
		parts_.rotate->setBounds(width() - kRotateWidth - kInset, y + kInset, kRotateWidth, parts_.rotateHeight);
		if (onInset) {
			onInset({ width() - kRotateWidth - kInset, kInset, kRotateWidth, parts_.rotateHeight });
		}
	}
	y += parts_.padHeight + kGap;
	const float boxW = (width() - 2.0f * kGap) / 3.0f;
	for (size_t i = 0; i < parts_.place.size(); ++i) {
		if (parts_.place[i] != nullptr) {
			parts_.place[i]->setBounds(static_cast<float>(i) * (boxW + kGap), y, boxW, kBoxHeight);
		}
	}
	y += kBoxHeight + kGap;
	float x = 0.0f;
	for (const RowPart& p : parts_.verbs) {
		p.frame->setBounds(x, y + (kRowHeight - p.height) * 0.5f, p.width, p.height);
		x += p.width + kGap;
	}
}

void TerrainCluster::draw(visage::Canvas& canvas) {
	drawSectionHeading(canvas, "TERRAIN", 0.0f, 1.0f, width() - 2.0f * kButtonW - 3.0f * kGap);
}

void TerrainCluster::setHistory(EditHistory* history) {
	undo_.setHistory(history);
	redo_.setHistory(history);
}

void TerrainCluster::refresh() {
	undo_.refresh();
	redo_.refresh();
}

} // namespace feathers::ui
