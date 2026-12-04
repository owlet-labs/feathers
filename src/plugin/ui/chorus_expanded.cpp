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

#include "plugin/ui/chorus_expanded.h"

#include <algorithm>

namespace feathers::ui {

ChorusExpanded::ChorusExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier) {
	face_ = std::make_unique<ChorusFace>(ChorusFace::Surface::Window, host, id, registry, notifier, *this);
}

visage::Point ChorusExpanded::minimumSize() const {
	const visage::Point m = ChorusFace::windowMinimum();
	return { m.x + 2.0f * kPad, m.y + 2.0f * kPad };
}

void ChorusExpanded::modulationBound(ModState* mod, EditHistory* history) { face_->setModulation(mod, history); }

void ChorusExpanded::layOut() {
	face_->layOutWindow({ kPad, kPad, std::max(0.0f, static_cast<float>(width()) - 2.0f * kPad), std::max(0.0f, static_cast<float>(height()) - 2.0f * kPad) });
}

void ChorusExpanded::resized() { layOut(); }

bool ChorusExpanded::updateContent() {
	const ChorusFace::Changes c = face_->refresh();
	if (c.gates) {
		redraw();
	}
	return c.any();
}

void ChorusExpanded::draw(visage::Canvas&) {
	// NO GROUND OF ITS OWN — the overlay's panel is already a raised surface.
}

} // namespace feathers::ui
