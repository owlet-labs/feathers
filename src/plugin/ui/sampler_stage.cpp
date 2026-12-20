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

#include "plugin/ui/sampler_stage.h"

#include "fx/sampler/sampler_types.h"
#include "plugin/gui_bridge.h"
#include "plugin/ui/theme.h"

namespace feathers::ui {

namespace smp = fx::sampler;

SamplerStage::SamplerStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier)
    : bridge_(bridge), registry_(registry), notifier_(notifier), host_(bridge) {
	follow();
}

SamplerStage::~SamplerStage() = default;

void SamplerStage::follow() {
	// THE ROOT'S SAMPLER, AS IT IS NOW: none while the root holds another kind (or nothing), and a new window for a new device or a new instance of it.
	DeviceInstanceId root = bridge_.rootDevice();
	if (root != kNoInstance && !device::sameTag(bridge_.chainRecord().rowOf(root).tag.data(), smp::kEngineTraits.tag)) {
		root = kNoInstance;
	}
	// THE INSTANCE BY ITS SERIAL, NOT ITS ADDRESS (`ContainerBodies::surfaceSerialOf`): one rebuilt where the freed one was has its address.
	const uint64_t surface = root != kNoInstance ? bridge_.fxBodies().surfaceSerialOf(root) : 0;
	if (root == device_ && surface == surface_ && (window_ != nullptr) == (root != kNoInstance)) {
		return;
	}
	if (window_ != nullptr) {
		removeChild(window_.get());
		window_.reset();
	}
	device_ = root;
	surface_ = surface;
	if (root == kNoInstance) {
		redraw();
		return;
	}
	window_ = std::make_unique<SamplerExpanded>(host_, registry_, root, notifier_, smp::kEngineDescriptor);
	if (mod_ != nullptr) {
		window_->setModulation(mod_, history_);
	}
	addChild(window_.get());
	resized();
	redraw();
}

void SamplerStage::setModulation(ModState* state, EditHistory* history) {
	mod_ = state;
	history_ = history;
	if (window_ != nullptr) {
		window_->setModulation(state, history);
	}
}

void SamplerStage::update() {
	follow();
	if (window_ != nullptr) {
		(void)window_->updateContent();
	}
}

void SamplerStage::resized() {
	if (window_ != nullptr) {
		window_->setBounds(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
	}
}

void SamplerStage::draw(visage::Canvas& canvas) {
	canvas.setColor(kSurface);
	canvas.fill(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
}

} // namespace feathers::ui
