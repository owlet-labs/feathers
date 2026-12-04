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
#include "plugin/ui/fx_card.h"
#include "plugin/ui/widget_registry.h"

#include <memory>
#include <vector>

// THE CHORUS'S CARD — the picture (the taps' sweep over the mono fold) with Mode and Voices, five knobs and Sync with the Mono safe pill under it. The widgets are
// `ChorusFace`'s; this is the FxCard around them: the head, the fold and the lane height. `ResonateCard` is the template it follows.

namespace feathers::ui {

class ChorusCard final : public FxCard {
public:
	ChorusCard(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier = nullptr);
	/// **A LANE OR A SLOT IS NOT AN ID** — see `GenericCard`.
	ChorusCard(backplane::DeviceHost&, WidgetRegistry&, size_t, Notifier* = nullptr) = delete;

	bool headEnabled() const override;
	void resized() override;
	float laneHeightAt(float cardWidth) const override;
	float laneExtent(float cross) const override;
	void setModulation(ModState* mod, EditHistory* history) override;
	void foldedChanged() override;
	bool updateContent() override;
	void drawHeadExtras(visage::Canvas& canvas) override;

	const device::Descriptor* descriptor() const override { return &fx::chorus::kDescriptor; }
	const backplane::DeviceHost* deviceHost() const override { return &host_; }
	DeviceInstanceId device() const override { return device_; }

	static constexpr float kPad = 10.0f;
	[[nodiscard]] static constexpr float foldedHeight() { return kSlotHeadHeight; }
	[[nodiscard]] float openHeightAt(float cardWidth) const;

	[[nodiscard]] const ChorusFace& face() const { return *face_; }
	[[nodiscard]] std::vector<fx::chorus::Param> addressedParamsForTest() const;
	[[nodiscard]] visage::Frame* widgetForTest(fx::chorus::Param p) const { return face_->widgetFor(p); }

private:
	device::Modulatable* enableModulatable() override;
	void layOut();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	Notifier* notifier_ = nullptr;
	std::unique_ptr<ChorusFace> face_;
};

} // namespace feathers::ui
