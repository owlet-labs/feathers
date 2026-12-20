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

#include "plugin/bridge_device_host.h"
#include "plugin/ui/sampler_card.h"

#include <visage/ui.h>

#include <memory>

// THE SAMPLER ENGINE'S STAGE — what Explore shows while the engine is the Sampler, in the terrain's place: the root chain's Sampler as its window
// (`SamplerExpanded` over `fx::sampler::kEngineDescriptor`): the sample as a picture with its markers, and every control the engine's device has, each
// of which changes what is heard. Rebuilt when the root's device changes (a load, an engine switch): keyed on the id and the instance the host files for
// it, never on an address alone.

namespace feathers {
class ParamBridge;
}

namespace feathers::ui {

class Notifier;
class WidgetRegistry;
struct ModState;
class EditHistory;

class SamplerStage final : public visage::Frame {
public:
	SamplerStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier = nullptr);
	~SamplerStage() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	void setModulation(ModState* state, EditHistory* history);
	/// THE EDITOR'S BEAT: follows the root, and lets the window read its device.
	void update();

	/// TEST SEAMS: the window over the root's Sampler, or null while the root holds none.
	[[nodiscard]] SamplerExpanded* windowForTest() const noexcept { return window_.get(); }
	[[nodiscard]] DeviceInstanceId deviceForTest() const noexcept { return device_; }

private:
	void follow();

	ParamBridge& bridge_;
	WidgetRegistry& registry_;
	Notifier* notifier_;
	BridgeDeviceHost host_;
	std::unique_ptr<SamplerExpanded> window_;
	DeviceInstanceId device_ = kNoInstance;
	uint64_t surface_ = 0; ///< the filed instance's serial (`ContainerBodies::surfaceSerialOf`), 0 for none
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;
};

} // namespace feathers::ui
