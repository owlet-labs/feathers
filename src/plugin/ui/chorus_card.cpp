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

#include "plugin/ui/chorus_card.h"

#include "plugin/ui/theme.h"

#include <algorithm>

namespace feathers::ui {

namespace ch = fx::chorus;

namespace {
/// WHERE THE BODY STARTS UNDER THE HEAD — `ResonateCard`'s.
constexpr float kBodyTop = FxCard::kSlotHeadHeight + 4.0f;
} // namespace

ChorusCard::ChorusCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	face_ = std::make_unique<ChorusFace>(ChorusFace::Surface::Card, host_, device_, registry, notifier_, *this);
	// THE HEAD'S OCCUPANTS — `ResonateCard`'s, word for word.
	onMouseDown() = [this](const visage::MouseEvent& e) {
		noteCardPress(e);
		if (slotMenuAt(e.position)) {
			pressSlotMenu();
		}
		else if (const auto nowOn = enablePressAt(e.position)) {
			if (notifier_ != nullptr) {
				notifier_->say(*nowOn ? "Chorus on" : "Chorus off");
			}
		}
	};
}

device::Modulatable* ChorusCard::enableModulatable() { return &face_->control(ch::Param::Enabled); }

bool ChorusCard::headEnabled() const { return face_->control(ch::Param::Enabled).value() >= 0.5; }

void ChorusCard::setModulation(ModState* mod, EditHistory* history) { face_->setModulation(mod, history); }

// THE OUTPUTS STRIP (the two sweeps) takes its rows under the face.
float ChorusCard::openHeightAt(float cardWidth) const { return kBodyTop + ChorusFace::cardHeight() + kPad + outputStripHeightAt(cardWidth); }

float ChorusCard::laneHeightAt(float cardWidth) const { return folded() ? foldedHeight() : openHeightAt(cardWidth); }

float ChorusCard::laneExtent(float cross) const {
	if (folded()) {
		return kCardHeadHeight;
	}
	return FxCard::laneExtent(cross);
}

void ChorusCard::layOut() {
	// `setBounds` UNCONDITIONALLY, every time (the DPI rule) — the face does nothing else.
	face_->layOutCard(bodyLeft() + kPad, kBodyTop, std::max(0.0f, bodyWidth() - 2.0f * kPad), !folded());
}

void ChorusCard::resized() { layOut(); }

void ChorusCard::foldedChanged() { layOut(); }

void ChorusCard::drawHeadExtras(visage::Canvas& canvas) { drawSlotMenu(canvas, kMuted); }

bool ChorusCard::updateContent() {
	const ChorusFace::Changes c = face_->refresh();
	if (c.gates) {
		redraw();
	}
	return c.any();
}

std::vector<ch::Param> ChorusCard::addressedParamsForTest() const {
	std::vector<ch::Param> out = face_->addressedParams();
	out.push_back(ch::Param::Enabled);
	return out;
}

} // namespace feathers::ui
