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

#pragma once

#include "backplane/device_host.h"
#include "fx/chorus/chorus_types.h"
#include "plugin/ui/chorus_face.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <string>
#include <vector>

// THE CHORUS'S WINDOW — the card's widgets large, and the rest: Shape and Seed (Drift's wander), the ears' Offset, Feedback, and the wet's HP and LP. The widgets are
// `ChorusFace`'s, built for the window surface, so every control the card has is here.

namespace feathers::ui {

class ChorusExpanded final : public ExpandedView {
public:
	ChorusExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	ChorusExpanded(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	visage::Point minimumSize() const override;
	std::string title() const override { return "Chorus"; }
	void modulationBound(ModState* mod, EditHistory* history) override;
	bool updateContent() override;

	static constexpr float kPad = 14.0f;

	[[nodiscard]] const ChorusFace& face() const { return *face_; }
	[[nodiscard]] std::vector<fx::chorus::Param> addressedParamsForTest() const { return face_->addressedParams(); }

private:
	void layOut();

	std::unique_ptr<ChorusFace> face_;
};

} // namespace feathers::ui
