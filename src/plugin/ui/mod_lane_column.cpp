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

#include "plugin/ui/mod_lane_column.h"
#include "plugin/ui/mod_panel.h"

#include "plugin/ui/theme.h"
#include "rack/inner_chain.h"

#include <algorithm>

namespace feathers::ui {

// THE SYNTH'S MODULATOR LANE IS THE SPEC: the container's lane is exactly as wide, its cards as wide, its gutters the same (`ModPanel::kPadX`, `ModPanel::kCardWidth`).
static_assert(ModLaneColumn::kBuiltWidth == ModPanel::kWidth);
static_assert(ChainColumn::kPadX == ModPanel::kPadX);
static_assert(kModCardWidth == ModPanel::kCardWidth);

ModLaneColumn::ModLaneColumn(Provider provider, WidgetRegistry& registry, ModState& mod, EditHistory& history, Notifier* notifier)
    : provider_(std::move(provider)), registry_(registry), mod_(mod), history_(history), notifier_(notifier) {}

ModLaneColumn::~ModLaneColumn() {
	dropColumn();
}

visage::Bounds ModLaneColumn::buttonBounds() const {
	return column_ != nullptr ? visage::Bounds {} : visage::Bounds { 0.0f, kHeadHeight, static_cast<float>(width()), ChainColumn::kAddHeight };
}

void ModLaneColumn::dropColumn() {
	if (column_ != nullptr) {
		removeChild(column_.get());
		column_.reset();
	}
	bridge_ = nullptr;
}

void ModLaneColumn::rebuild(void* surface) {
	dropColumn();
	surface_ = surface;
	rack::InnerChain* lane = provider_.lane != nullptr && surface != nullptr ? provider_.lane(surface, false) : nullptr;
	bridge_ = lane != nullptr ? lane->bridge() : nullptr;
	if (bridge_ != nullptr) {
		if (provider_.bind != nullptr) {
			provider_.bind(*bridge_);
		}
		column_ = std::make_unique<ChainColumn>(*bridge_, registry_, mod_, history_, notifier_);
		column_->setAdmit(provider_.admit);
		column_->setPresentedOn(presenter_);
		column_->setNest(nest_);
		addChild(column_.get());
	}
	resized();
	redraw();
	if (builtChanged_ != nullptr) {
		builtChanged_();
	}
}

bool ModLaneColumn::update() {
	void* surface = provider_.surface != nullptr ? provider_.surface() : nullptr;
	const bool present = provider_.lane != nullptr && surface != nullptr && provider_.lane(surface, false) != nullptr;
	if (surface != surface_ || present != (column_ != nullptr)) {
		rebuild(surface);
		return true;
	}
	if (column_ != nullptr) {
		column_->syncCards(); // the lane can change without this column having asked (a patch load fills it)
	}
	return false;
}

bool ModLaneColumn::create() {
	void* surface = provider_.surface != nullptr ? provider_.surface() : nullptr;
	if (surface == nullptr || provider_.lane == nullptr || provider_.lane(surface, true) == nullptr) {
		return false;
	}
	rebuild(surface);
	return column_ != nullptr;
}

void ModLaneColumn::setPresentedOn(SurfaceLayers* host) {
	presenter_ = host;
	if (column_ != nullptr) {
		column_->setPresentedOn(host);
	}
}

void ModLaneColumn::setNest(DeviceNest nest) {
	nest_ = nest;
	if (column_ != nullptr) {
		column_->setNest(nest);
	}
}

void ModLaneColumn::offeredControls(std::vector<Offered>& out) const {
	if (provider_.offers == nullptr) {
		return;
	}
	std::vector<const device::Modulatable*> stood;
	provider_.offers(stood);
	for (const device::Modulatable* control : stood) {
		out.push_back({ control, Road::Face });
	}
}

void ModLaneColumn::resized() {
	if (column_ != nullptr) {
		column_->setBounds(0.0f, kHeadHeight, static_cast<float>(width()), std::max(0.0f, static_cast<float>(height()) - kHeadHeight));
	}
}

void ModLaneColumn::draw(visage::Canvas& canvas) {
	canvas.setColor(kMuted);
	drawTracked(canvas, "MODULATORS", font(kControlSize), kControlTracking, ChainColumn::kPadX, 2.0f, 14.0f); // inset as the synth lane's heading (`ModPanel::kPadX`)
	const visage::Bounds add = buttonBounds();
	if (add.width() <= 0.0f) {
		return;
	}
	canvas.setColor(withAlpha(kLine, 0.6f));
	canvas.roundedRectangle(add.x(), add.y(), add.width(), add.height(), 4.0f);
	canvas.setColor(kMuted);
	canvas.text("+ Modulator", font(kKnobLabelSize), visage::Font::kCenter, add.x(), add.y(), add.width(), add.height());
}

const char* ModLaneColumn::tooltipAt(visage::Point local) const {
	if (column_ != nullptr || !buttonBounds().contains(local)) {
		return nullptr;
	}
	return "Add a modulator to this container's lane. An envelope, an LFO or another modulator (or a note effect) there moves the controls of the devices inside, and the lane is built the first time one is put in it.";
}

void ModLaneColumn::mouseDown(const visage::MouseEvent& e) {
	if (column_ == nullptr && buttonBounds().contains(e.position) && create() && column_ != nullptr) {
		column_->showAddMenu();
	}
}

} // namespace feathers::ui
