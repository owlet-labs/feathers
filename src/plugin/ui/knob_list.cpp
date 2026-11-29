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

#include "plugin/ui/knob_list.h"

#include "plugin/ui/card_wheel_gate.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {
constexpr float kWheelNotch = 40.0f;
}

KnobList::KnobList(KnobListSource& source, size_t firstSlot, Notifier* notifier) : source_(source), firstSlot_(firstSlot), notifier_(notifier) {
	installTooltipHover(*this, *this);
}

KnobList::~KnobList() = default;

float KnobList::contentHeight() const { return count_ == 0 ? 0.0f : static_cast<float>(count_) * kPitch - kRowGap; }

void KnobList::setModulation(ModState* mod, EditHistory* history) {
	mod_ = mod;
	history_ = history;
	for (Row& r : rows_) {
		r.knob->setModulation(mod, history);
	}
}

void KnobList::reset() {
	for (Row& r : rows_) {
		r.item = kNoItem;
		r.name.clear();
	}
	count_ = 0;
}

void KnobList::ensureRows() {
	// AS MANY AS CAN BE IN VIEW AT ONCE (one cut at each edge), and no more than there are items.
	const size_t room = height() <= 0 ? 0 : static_cast<size_t>(std::ceil(static_cast<float>(height()) / kPitch)) + 1;
	const size_t want = std::min(room, count_);
	while (rows_.size() < want) {
		const size_t slot = firstSlot_ + rows_.size();
		Row row;
		row.name = source_.name(0);
		row.knob = std::make_unique<Knob>(source_.bind(slot, 0), row.name.c_str(), notifier_);
		row.knob->setLabelPlacement(Knob::LabelPlacement::Right);
		row.knob->setFaceDiameter(kKnobDiameter);
		row.knob->setModulation(mod_, history_);
		addChild(row.knob.get());
		rows_.push_back(std::move(row));
		rows_.back().knob->setLabel(rows_.back().name.c_str()); // the string has its final address now
	}
	for (size_t i = 0; i < rows_.size(); ++i) {
		rows_[i].knob->setLabel(rows_[i].name.c_str()); // a grown vector moved the strings
	}
}

void KnobList::layOutRows() {
	// THE ITEMS IN VIEW, EACH IN THE SLOT OF ITS INDEX MODULO THE POOL, so a row that stays in view keeps its widget (and a hand on it) while the list moves.
	const size_t pool = rows_.size();
	if (pool == 0) {
		return;
	}
	const auto first = static_cast<size_t>(scroll_.offset / kPitch);
	std::vector<bool> used(pool, false);
	for (size_t n = 0; n < pool; ++n) {
		const size_t item = first + n;
		const size_t i = item % pool;
		Row& row = rows_[i];
		if (item >= count_ || used[i]) {
			continue;
		}
		if (row.item != item && source_.held(firstSlot_ + i)) {
			continue;
		}
		used[i] = true;
		if (row.item != item) {
			row.item = item;
			(void)source_.bind(firstSlot_ + i, item);
		}
	}
	const float rowWidth = std::max(0.0f, static_cast<float>(width()) - kBarGrab);
	for (size_t i = 0; i < pool; ++i) {
		Row& row = rows_[i];
		const float y = row.item == kNoItem ? 0.0f : static_cast<float>(row.item) * kPitch - scroll_.offset;
		const bool shown = used[i] && y + kRowHeight > 0.0f && y < static_cast<float>(height());
		row.knob->setVisible(shown);
		row.knob->setBounds(0.0f, y, rowWidth, kRowHeight); // unconditionally: a scale change moves no logical rectangle
	}
}

bool KnobList::refresh() {
	bool changed = false;
	if (const size_t n = source_.count(); n != count_) {
		count_ = n;
		for (Row& r : rows_) {
			r.item = kNoItem;
		}
		while (rows_.size() > count_) {
			removeChild(rows_.back().knob.get());
			rows_.pop_back();
		}
		changed = true;
	}
	scroll_.clamp(contentHeight(), static_cast<float>(height()));
	ensureRows();
	layOutRows();
	for (size_t i = 0; i < rows_.size(); ++i) {
		Row& row = rows_[i];
		if (row.item == kNoItem || !row.knob->isVisible()) {
			continue; // a row out of view costs nothing
		}
		const device::Modulatable& control = source_.bind(firstSlot_ + i, row.item);
		std::string name = source_.name(row.item);
		std::string text = control.text();
		const double value = control.value();
		if (name != row.name || text != row.text || value != row.shown) {
			row.name = std::move(name);
			row.text = std::move(text);
			row.shown = value;
			row.knob->setLabel(row.name.c_str());
			row.knob->redraw();
			changed = true;
		}
	}
	if (changed) {
		redraw();
	}
	return changed;
}

void KnobList::resized() {
	scroll_.clamp(contentHeight(), static_cast<float>(height()));
	ensureRows();
	layOutRows();
}

void KnobList::scrollTo(float offset) {
	if (scroll_.set(offset, contentHeight(), static_cast<float>(height()))) {
		layOutRows();
		(void)refresh();
		redraw();
	}
}

bool KnobList::mouseWheel(const visage::MouseEvent& e) {
	if (!cardTakesWheel(*this, e) || ScrollColumn::maxOffset(contentHeight(), static_cast<float>(height())) <= 0.0f) {
		return false; // nothing to scroll, or not the focused card: the wheel goes on to whatever holds the list
	}
	const float before = scroll_.offset;
	scrollTo(scroll_.offset - e.precise_wheel_delta_y * kWheelNotch);
	return scroll_.offset != before;
}

void KnobList::mouseDown(const visage::MouseEvent& e) {
	const float view = static_cast<float>(height());
	draggingBar_ = e.position.x >= static_cast<float>(width()) - kBarGrab && ScrollColumn::maxOffset(contentHeight(), view) > 0.0f;
	if (!draggingBar_) {
		return;
	}
	const float top = scroll_.thumbTop(contentHeight(), view);
	const float length = ScrollColumn::thumbLength(contentHeight(), view);
	// A PRESS ON THE THUMB drags it from where it was taken; one beside it brings the thumb's middle to the hand.
	barGrab_ = e.position.y >= top && e.position.y < top + length ? e.position.y - top : length * 0.5f;
	mouseDrag(e);
}

void KnobList::mouseDrag(const visage::MouseEvent& e) {
	if (draggingBar_) {
		scrollTo(ScrollColumn::offsetForThumbTop(e.position.y - barGrab_, contentHeight(), static_cast<float>(height())));
	}
}

void KnobList::draw(visage::Canvas& canvas) {
	scroll_.drawBar(canvas, static_cast<float>(width()) - kBarWidth, contentHeight(), static_cast<float>(height()), withAlpha(kMuted, 0.5f));
}

device::Modulatable* KnobList::controlFor(size_t item) const {
	for (size_t i = 0; i < rows_.size(); ++i) {
		if (rows_[i].item == item && rows_[i].knob->isVisible()) {
			return &source_.bind(firstSlot_ + i, item);
		}
	}
	return nullptr;
}

Knob* KnobList::rowFor(size_t item) const {
	for (const Row& r : rows_) {
		if (r.item == item && r.knob->isVisible()) {
			return r.knob.get();
		}
	}
	return nullptr;
}

} // namespace feathers::ui
