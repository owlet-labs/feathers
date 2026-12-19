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

#include "plugin/ui/fm_warp_box.h"

#include "fx/fmsource/fm_warp.h"
#include "plugin/ui/menu_anchor.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_box.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace fsrc = fx::fmsource;

namespace {
std::string letter(int lane) { return std::string(1, static_cast<char>('A' + lane)); }
} // namespace

FmWarpBox::FmWarpBox(device::Modulatable& type, device::Modulatable& input, Notifier* notifier) : type_(type), input_(input), notifier_(notifier) {
	onMouseDown() = [this](const visage::MouseEvent&) {
		if (live()) {
			showMenuAt(menu(), *this, { 0.0f, 0.0f, width(), height() });
		}
	};
	// LAST, after every `=` above — see `installTooltipHover`.
	installTooltipHover(*this, *this);
}

void FmWarpBox::setPlace(int lane, bool hasPhase, bool bends) {
	lane_ = lane;
	hasPhase_ = hasPhase;
	bends_ = bends;
	redraw();
}

int FmWarpBox::typeNow() const { return std::clamp(static_cast<int>(std::lround(type_.value())), 0, fsrc::kWarpTypeCount - 1); }
int FmWarpBox::inputNow() const { return std::clamp(static_cast<int>(std::lround(input_.value())), 0, fsrc::kWarpSourceCount - 1); }

std::string FmWarpBox::readout() const {
	const int type = typeNow();
	if (type == 0 || (!bends_ && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase)) {
		return "Off"; // none, or a phase warp where there is no cycle to bend (stored, inert)
	}
	const std::string name = fsrc::kWarpTypes[type].name;
	if (fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase) {
		return name; // it bends its own read: there is nothing to name a source for
	}
	const int input = inputNow();
	if (input == fsrc::kWarpSourceNone) {
		return name + ", no input";
	}
	const int from = fsrc::warpSourceLane({ type, 0.0f, input, 0.0f }, static_cast<size_t>(std::max(lane_, 0)));
	if (from < 0) {
		return name + ", no input";
	}
	// SHORT ENOUGH FOR THE BOX: Normal says "next" rather than the letter and a note (the menu's row names both).
	return name + " from " + (input == fsrc::kWarpSourceNormal ? std::string("next") : letter(from));
}

visage::PopupMenu FmWarpBox::menu() {
	const int type = typeNow();
	const int input = inputNow();
	visage::PopupMenu menu;
	addChoiceRow(menu, 0, fsrc::kWarpTypes[0].name, type == 0 || (!bends_ && fsrc::kWarpTypes[type].route == fsrc::WarpRoute::Phase));
	for (int t = 1; t < fsrc::kWarpTypeCount; ++t) {
		const fsrc::WarpRoute route = fsrc::kWarpTypes[t].route;
		if (!bends_ && route == fsrc::WarpRoute::Phase) {
			continue; // a VIEW: the row is skipped, the ids (type * kStride + input) and the stored labels are as they were
		}
		if (!hasPhase_ && (route == fsrc::WarpRoute::Pm || route == fsrc::WarpRoute::Phase)) {
			continue; // a Noise oscillator has no phase for it to move
		}
		if (route == fsrc::WarpRoute::Phase) {
			addChoiceRow(menu, t * kStride + input, fsrc::kWarpTypes[t].name, t == type); // one pick, the input left as it was
			continue;
		}
		if (lane_ < 0 || lane_ >= 3) {
			continue; // no lane after the last one to hear (and none at all in the rack)
		}
		visage::PopupMenu sub(fsrc::kWarpTypes[t].name);
		const auto row = [&](int in, const std::string& name) { addChoiceRow(sub, t * kStride + in, name, t == type && in == input); };
		if (lane_ >= 0 && lane_ < 3) {
			row(fsrc::kWarpSourceNormal, "Normal (lane " + letter(lane_ + 1) + ")");
		}
		for (int from = lane_ + 1; from < fsrc::kWarpLanes; ++from) {
			row(fsrc::kWarpSourceLaneA + from, "Lane " + letter(from));
		}
		row(fsrc::kWarpSourceNone, "None");
		menu.addSubMenu(std::move(sub));
	}
	menu.onSelection() = [this](int id) { pick(id); };
	return menu;
}

void FmWarpBox::pick(int id) {
	if (id < 0) {
		return;
	}
	const int type = id / kStride;
	const int input = id % kStride;
	if (type >= fsrc::kWarpTypeCount || input >= fsrc::kWarpSourceCount) {
		return;
	}
	if (type != 0) { // Off keeps the input it had, so switching back finds it
		input_.beginGesture();
		input_.setValue(static_cast<double>(input));
		input_.endGesture();
	}
	type_.beginGesture();
	type_.setValue(static_cast<double>(type));
	type_.endGesture();
	if (notifier_ != nullptr) {
		notifier_->say(std::string(type_.desc().name) + ' ' + readout());
	}
	redraw();
}

void FmWarpBox::draw(visage::Canvas& canvas) {
	// A MENU BOX'S FACE, as the compact `ValueBox` over it draws one: the surface, the value, and the caret (two strokes) at the right that says a list opens.
	canvas.setColor(kSurface);
	canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 4.0f);
	const float caretX = width() - ValueBox::kCompactPadX - ValueBox::kCaretWidth;
	canvas.setColor(live() ? kInk : withAlpha(kMuted, 0.5f));
	canvas.text(readout(), font(kKnobReadoutSize), visage::Font::kCenter, ValueBox::kCompactPadX, 0.0f, std::max(caretX - ValueBox::kCaretGap - ValueBox::kCompactPadX, 0.0f), height());
	if (live()) {
		const float top = height() * 0.5f - ValueBox::kCaretHeight * 0.5f;
		const float middle = caretX + ValueBox::kCaretWidth * 0.5f;
		canvas.setColor(kMuted);
		canvas.segment(caretX, top, middle, top + ValueBox::kCaretHeight, 1.0f, true);
		canvas.segment(middle, top + ValueBox::kCaretHeight, caretX + ValueBox::kCaretWidth, top, 1.0f, true);
	}
}

} // namespace feathers::ui