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
#include "plugin/ui/plugin_dock.h"

#include "plugin/ui/menu_anchor.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace {

/// How far apart the points stand that the view's place is asked about, in logical pixels: closer than anything of ours is narrow.
constexpr float kProbeStep = 24.0f;

} // namespace

PluginDockView::PluginDockView(std::shared_ptr<DockLink> link) : link_(std::move(link)) {
	if (const DockablePlugin* plugin = link_->plugin; plugin != nullptr) {
		const PluginWindowHead& head = plugin->head();
		setWatched(head.host, head.descriptor, head.device);
		setNest(head.nest);
		name_ = head.name;
		menu_ = head.openMenu;
		plugin->viewSize(&viewWidth_, &viewHeight_);
	}
}

PluginDockView::~PluginDockView() {
	// A LAYER DESTROYED WITH ITS PANELS UP dismisses none of them: the view still goes home.
	if (held_ && link_->plugin != nullptr) {
		link_->plugin->undock(false);
	}
}

visage::Point PluginDockView::minimumSize() const {
	const float scale = scale_ > 0.0f ? scale_ : 1.0f;
	return { std::ceil(static_cast<float>(viewWidth_) / scale) + 2.0f * kRing, std::ceil(static_cast<float>(viewHeight_) / scale) + 2.0f * kRing };
}

std::string PluginDockView::title() const { return name_; }

bool PluginDockView::hasDeviceMenu() const { return !menu_.expired(); }

void PluginDockView::openDeviceMenu(const SlotMenuOrigin& origin) {
	if (const std::shared_ptr<PluginWindowMenu> open = menu_.lock(); open != nullptr) {
		(*open)(origin);
	}
}

void PluginDockView::dismissed(bool byHand) {
	held_ = false;
	if (link_->plugin != nullptr) {
		link_->plugin->undock(byHand);
	}
}

bool PluginDockView::covered() {
	for (const visage::Frame* at = this; at != nullptr; at = at->parent()) {
		if (!at->isVisible()) {
			return true;
		}
	}
	if (menuOpenFor(*this)) {
		return true;
	}
	visage::Frame* const top = topParentFrame();
	const visage::Point origin = positionInWindow() - top->positionInWindow();
	const visage::Point room = minimumSize(); // the view's own rectangle: the panel may give a content more height than that
	const float right = std::min(width(), room.x) - kRing - 1.0f;
	const float bottom = std::min(height(), room.y) - kRing - 1.0f;
	for (float y = kRing + 1.0f;; y = std::min(y + kProbeStep, bottom)) {
		for (float x = kRing + 1.0f;; x = std::min(x + kProbeStep, right)) {
			const visage::Frame* hit = top->frameAtPoint(origin + visage::Point { x, y });
			bool ours = hit == nullptr;
			for (; hit != nullptr && !ours; hit = hit->parent()) {
				ours = hit == this;
			}
			if (!ours) {
				return true;
			}
			if (x >= right) {
				break;
			}
		}
		if (y >= bottom) {
			return false;
		}
	}
}

bool PluginDockView::updateContent() {
	DockablePlugin* const plugin = link_->plugin;
	if (plugin == nullptr || !held_) {
		return false;
	}
	bool told = false;
	int w = 0;
	int h = 0;
	plugin->viewSize(&w, &h);
	if (const float scale = dpiScale(); w != viewWidth_ || h != viewHeight_ || scale != scale_) {
		viewWidth_ = w;
		viewHeight_ = h;
		scale_ = scale;
		minimumSizeChanged();
		told = true;
	}
	uint32_t rgb = 0;
	if (const bool glow = plugin->glowing(&rgb); glow != glow_ || rgb != glowRgb_) {
		glow_ = glow;
		glowRgb_ = rgb;
		redraw();
		told = true;
	}
	if (plugin->away() || link_->editor == 0 || !(scale_ > 0.0f)) {
		return told;
	}
	const visage::Point at = positionInWindow() + visage::Point { kRing, kRing };
	if (!plugin->standIn(link_->editor, static_cast<int>(std::lround(at.x * scale_)), static_cast<int>(std::lround(at.y * scale_)), !covered())) {
		plugin->undock(true); // the view's window is gone: nothing is left to show
	}
	return told;
}

void PluginDockView::draw(visage::Canvas& canvas) {
	if (!glow_) {
		return; // the panel's own ground
	}
	const visage::Point room = minimumSize(); // the plugin's view stands inside it, over the middle
	canvas.setColor(0xff000000u | glowRgb_);
	canvas.fill(0.0f, 0.0f, room.x, room.y);
}

} // namespace feathers::ui
