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

#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/hosted_window.h"

#include <memory>
#include <string>

// **A HOSTED PLUGIN'S EDITOR DOCKED IN OURS**: a panel of the expanded layer, with the head every panel of ours wears, and the plugin's own native window
// standing in it. The plugin is told nothing: the window it was given as its parent moves from the window of our kind it opened in into the editor's, and
// back. A native window paints above everything we draw, so it steps out of sight whenever anything of ours stands over its place.

namespace feathers::ui {

/// A PLUGIN'S WINDOW AS THE EDITOR TAKES IT IN: what the docked panel asks of it. The window owns the plugin's view throughout. MESSAGE THREAD.
class DockablePlugin {
public:
	[[nodiscard]] virtual const PluginWindowHead& head() const = 0;
	/// The size of the plugin's view, in native pixels.
	virtual void viewSize(int* width, int* height) const = 0;
	/// Whether the assign glow is on round it, and in which colour (0xRRGGBB).
	[[nodiscard]] virtual bool glowing(uint32_t* rgb) const = 0;
	/// The editor is out of sight, and the view is in its own window until it is back.
	[[nodiscard]] virtual bool away() const = 0;
	/// THE VIEW STANDS IN `editor` AT (x, y) of it, shown or kept out of sight. False where the view's window is gone.
	[[nodiscard]] virtual bool standIn(uint64_t editor, int x, int y, bool shown) = 0;
	/// THE PANEL CLOSES: the view goes home, and then either its own window comes out again or, closed `byHand` (the panel's ✕), the plugin's editor closes.
	virtual void undock(bool byHand) = 0;

protected:
	~DockablePlugin() = default;
};

/// A HOLD ON ONE THAT MAY GO FIRST: the plugin's window empties it as it is destroyed.
struct DockLink {
	DockablePlugin* plugin = nullptr;
	/// The editor's own native window, as of its last beat.
	uint64_t editor = 0;
};

/// THE DOCKED PANEL'S CONTENT: the room the plugin's view stands in, and the ring round it that glows while the host assigns.
class PluginDockView final : public ExpandedView {
public:
	/// The ring's width round the view, in logical pixels.
	static constexpr float kRing = 4.0f;

	explicit PluginDockView(std::shared_ptr<DockLink> link);
	~PluginDockView() override;

	visage::Point minimumSize() const override;
	visage::Point maximumSize() const override { return minimumSize(); }
	std::string title() const override;
	bool hasDeviceMenu() const override;
	void openDeviceMenu(const SlotMenuOrigin& origin) override;
	[[nodiscard]] bool fixedSize() const override { return true; }
	/// FOLDS TO ITS HEAD with the plugin's view put away (the view stands in the editor only while its panel's content is visible: `covered`); it keeps running.
	[[nodiscard]] bool foldable() const override { return true; }
	[[nodiscard]] bool closesOnEscape() const override { return false; }
	[[nodiscard]] bool detachesByClosing() const override { return true; }
	[[nodiscard]] bool wantsClose() const override { return link_->plugin == nullptr; }
	void dismissed(bool byHand) override;
	bool updateContent() override;
	void draw(visage::Canvas& canvas) override;

	/// WHETHER ANYTHING OF OURS STANDS OVER THE VIEW'S PLACE: a menu, a panel above, any frame that would take the pointer there, or the panel out of sight.
	[[nodiscard]] bool covered();

private:
	std::shared_ptr<DockLink> link_;
	std::weak_ptr<PluginWindowMenu> menu_;
	std::string name_;
	/// THE PANEL HOLDS THE VIEW: from the first beat that stood it, until it is dismissed.
	bool held_ = true;
	int viewWidth_ = 0;
	int viewHeight_ = 0;
	float scale_ = 0.0f;
	bool glow_ = false;
	uint32_t glowRgb_ = 0;
};

} // namespace feathers::ui
