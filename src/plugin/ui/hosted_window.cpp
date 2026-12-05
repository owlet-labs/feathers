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
#include "plugin/ui/hosted_window.h"

#include "plugin/ui/theme.h"
#include "plugin/ui/menu_anchor.h"
#include "plugin/ui/plugin_dock.h"
#include "plugin/ui/window_kind.h"

#include <visage_app/application_window.h>
#include <visage_windowing/windowing.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace feathers::ui {

namespace {

/// THE HEAD'S SOURCE: the device as an expanded view asks about it. It draws nothing; the panel reads its name, enable and menu.
class HeadSource final : public ExpandedView {
public:
	/// `leaving` is told when a verb of the menu is about to take the device out, from inside the window's own dispatch.
	HeadSource(const PluginWindowHead& head, std::function<void()> leaving) : name_(head.name), menu_(head.openMenu), leaving_(std::move(leaving)) {
		setWatched(head.host, head.descriptor, head.device);
	}
	visage::Point minimumSize() const override { return { 0.0f, 0.0f }; }
	std::string title() const override { return name_; }
	bool hasDeviceMenu() const override { return !menu_.expired(); }
	void openDeviceMenu(const SlotMenuOrigin& origin) override {
		const std::shared_ptr<PluginWindowMenu> open = menu_.lock(); // held for the call, which may take its card away
		if (open == nullptr) {
			return;
		}
		SlotMenuOrigin ours = origin;
		ours.closeWindow = [leaving = leaving_, close = origin.closeWindow] {
			leaving();
			if (close) {
				close();
			}
		};
		(*open)(ours);
	}
	void offer(const std::shared_ptr<PluginWindowMenu>& menu) {
		if (menu_.expired()) {
			menu_ = menu;
		}
	}

private:
	std::string name_;
	std::weak_ptr<PluginWindowMenu> menu_;
	std::function<void()> leaving_;
};

/// THE ASSIGN GLOW, over the panel and under no pointer: the margin round the plugin's window, in the host's colour.
class Glow final : public visage::Frame {
public:
	Glow() { setIgnoresMouseEvents(true, false); }
	bool on = false;
	bool folded = false; ///< the window is its head alone: no margin to light
	uint32_t rgb = 0;
	void draw(visage::Canvas& canvas) override {
		if (!on || folded) {
			return;
		}
		const float pad = ExpandedOverlay::kPanelPad;
		const float top = ExpandedOverlay::kTitleHeight;
		canvas.setColor(0xff000000u | rgb);
		canvas.fill(0.0f, top, pad, std::max(0.0f, height() - top));
		canvas.fill(width() - pad, top, pad, std::max(0.0f, height() - top));
		canvas.fill(pad, height() - pad, std::max(0.0f, width() - 2.0f * pad), pad);
	}
};

/// EVERYTHING visage OWNS FOR ONE WINDOW, retired as one.
struct Shell {
	/// Its window is handing out its own events right now.
	bool delivering = false;
	std::unique_ptr<HeadSource> source;
	std::unique_ptr<ExpandedPanel> panel;
	std::unique_ptr<Glow> glow;
	std::unique_ptr<visage::ApplicationWindow> window; // declared last: it goes first, its frame tree points at the above
};

std::vector<std::unique_ptr<Shell>>& retired() {
	// NEVER DESTROYED AT PROCESS EXIT: visage may be gone by then. What waits here is freed on a beat (`releaseRetiredPluginWindows`).
	static auto* shells = new std::vector<std::unique_ptr<Shell>>;
	return *shells;
}

class PluginWindowFrame;

/// How many windows are handing out their events: visage's draw runs every timer there is, so an editor's beat, and with it a close or a release, can
/// run inside a delivery. Nothing retired is freed while this is not zero.
int& deliveries() {
	static int n = 0;
	return n;
}

/// Every window that stands, for the editor that opened it to put away and bring back. Never destroyed at process exit (see `retired`).
std::vector<PluginWindowFrame*>& standing() {
	static auto* frames = new std::vector<PluginWindowFrame*>;
	return *frames;
}

class PluginWindowFrame final : public hosting::PluginFrame, public DockablePlugin {
public:
	PluginWindowFrame(const PluginWindowHead& head, uint64_t transientFor, uint32_t width, uint32_t height, double scale)
	    : owner_(transientFor), head_(head), host_(head.host), device_(head.device), editorScale_(scale > 0.0 ? static_cast<float>(scale) : 1.0f),
	      scale_(editorScale_), width_(width), height_(height), shell_(std::make_unique<Shell>()) {
		standing().push_back(this);
		link_->plugin = this;
		shell_->source = std::make_unique<HeadSource>(head, [this] { inDispatch_ = true; });
		shell_->panel = std::make_unique<ExpandedPanel>(
		    [this] {
			    if (callbacks_.closeRequested != nullptr) {
				    callbacks_.closeRequested(callbacks_.ctx);
			    }
		    },
		    [this] {
			    dragging_ = !window_kind::systemDrag(native_) && window_kind::position(native_, &fromX_, &fromY_) && window_kind::pointer(&grabX_, &grabY_);
		    },
		    [this](visage::Point) {
			    // BY THE POINTER ON THE SCREEN: the window moves under the hand, so its own coordinates move with every step.
			    int x = 0;
			    int y = 0;
			    if (dragging_ && window_kind::pointer(&x, &y)) {
				    window_kind::moveTo(native_, fromX_ + x - grabX_, fromY_ + y - grabY_);
			    }
		    },
		    nullptr, nullptr, nullptr,
		    // THE FOLD, AS EVERY PANEL OF OURS HAS IT: a double-click on the head. Asked from inside this window's own event dispatch, so it is done on the next beat (`pump`).
		    [this] { foldAsked_ = !foldAsked_; });
		ExpandedPanel& panel = *shell_->panel;
		panel.wire();
		panel.setDetached(true); // a window of its own offers no chevron: its fold is the head's double-click
		panel.setTitle(head.name);
		panel.setTint(head.tint);
		panel.setEnableSource(shell_->source.get());
		panel.onKeyPress() = [this](const visage::KeyEvent& e) {
			if (e.keyCode() == visage::KeyCode::Escape && callbacks_.escape != nullptr) {
				callbacks_.escape(callbacks_.ctx);
				return true;
			}
			return false;
		};
		shell_->glow = std::make_unique<Glow>();
		shell_->window = std::make_unique<visage::ApplicationWindow>();
		shell_->window->addChild(shell_->panel.get());
		shell_->window->addChild(shell_->glow.get());
		shell_->window->onWindowContentsResized() += [this] { layOut(); };
		native_ = window_kind::show(*shell_->window, fullWidth(), fullHeight(), transientFor);
		if (native_ == 0) {
			return;
		}
		window_kind::hide(native_); // not shown until asked
		content_ = window_kind::makeChild(native_, padPx(), titlePx(), contentW(), contentH());
		layOut();
	}

	~PluginWindowFrame() override {
		std::erase(standing(), this);
		link_->plugin = nullptr; // a docked panel closes at its layer's next beat
		// THE CHILD FIRST (the plugin has let go of it), then the window. visage's objects are freed at once, except from inside this window's own dispatch (a verb of
		// the head's menu taking the device out, a beat that ran while the window delivered its events): those are taken apart and freed on a later beat.
		if (window_kind::exists(content_)) { // docked, it went with an editor window the host destroyed
			window_kind::destroyChild(content_);
		}
		if (shell_->window != nullptr) {
			shell_->window->onWindowContentsResized().clear();
		}
		window_kind::hide(native_);
		shell_->panel->setEnableSource(nullptr);
		shell_->panel->onKeyPress().clear();
		if (inDispatch_ || shell_->delivering) {
			if (shell_->window != nullptr) {
				// NOTHING MORE REACHES THE HEAD, whose callbacks are this frame's.
				shell_->window->removeChild(shell_->panel.get());
				shell_->window->removeChild(shell_->glow.get());
			}
			retired().push_back(std::move(shell_));
		}
	}

	[[nodiscard]] bool made() const { return native_ != 0 && content_ != 0; }

	uint64_t contentWindow() const override { return content_; }
	uint64_t windowId() const override { return native_; }
	Rect contentRect() const override { return { padPx(), titlePx(), contentW(), contentH() }; }
	int margin() const override { return padPx(); }
	void setContentSize(uint32_t width, uint32_t height) override {
		width_ = width;
		height_ = height;
		scale_ = window_kind::drawScaleFor(native_, editorScale_, owner_);
		window_kind::resize(*shell_->window, fullWidth(), fullHeight());
		if (standsIn_ == 0) {
			window_kind::placeChild(content_, padPx(), titlePx(), contentW(), contentH());
		}
		else if (window_kind::exists(content_)) { // docked: where it stands, at its new size
			window_kind::placeChild(content_, atX_, atY_, contentW(), contentH());
		}
		layOut(); // at once, from the size asked for: the window's own notice of it comes later, or not before the next draw
	}
	void setScale(double scale) override {
		if (scale > 0.0) {
			editorScale_ = static_cast<float>(scale);
			setContentSize(width_, height_); // our furniture follows the scale at once; the plugin keeps the size it has until it says another
		}
	}
	void show() override {
		shown_ = true;
		putAway_ = false;
		if (!docked_) {
			window_kind::raise(native_);
		}
	}
	void hide() override {
		shown_ = false;
		window_kind::hide(native_);
	}
	[[nodiscard]] uint64_t owner() const { return owner_; }
	void offerMenu(const backplane::DeviceHost* host, DeviceInstanceId device, const std::shared_ptr<PluginWindowMenu>& menu) {
		if (host == host_ && device == device_ && shell_ != nullptr) {
			shell_->source->offer(menu);
		}
	}
	/// THE EDITOR GOES OUT OF SIGHT: so does this, remembering where it stood. Docked, the view comes home first: the editor's window may be destroyed.
	void putAway() {
		if (docked_) {
			away_ = true;
			comeHome();
			return;
		}
		if (shown_ && !putAway_) {
			putAway_ = window_kind::position(native_, &keptX_, &keptY_);
			window_kind::hide(native_);
		}
	}
	/// AND COMES BACK: above whatever window now holds the editor, where it stood.
	void bringBack() {
		away_ = false; // a docked view is stood again by its panel's next beat
		if (putAway_ && !docked_) {
			putAway_ = false;
			window_kind::setTransient(native_, owner_);
			window_kind::raise(native_);
			window_kind::moveTo(native_, keptX_, keptY_);
		}
	}
	void setTitle(const std::string& title) override {
		shell_->panel->setTitle(title);
		shell_->window->setTitle(title);
		shell_->panel->redraw();
	}
	void setGlow(bool on, uint32_t rgb) override {
		shell_->glow->on = on;
		shell_->glow->rgb = rgb & 0xFFFFFFu;
		shell_->glow->redraw();
	}
	bool glow() const override { return shell_->glow->on; }
	int fd() const override { return shell_->window->window() != nullptr ? shell_->window->window()->posixFd() : -1; }
	void pump() override {
		if (foldAsked_) {
			foldAsked_ = false;
			setFolded(!folded_);
		}
		(void)shell_->panel->syncEnable();
		(void)shell_->panel->syncSide();
		if (const bool menu = shell_->source->hasDeviceMenu(); menu != menuShown_) {
			menuShown_ = menu;
			shell_->panel->redraw(); // the "..." goes and comes with whoever answers it
		}
		// DOCKED, THE PANEL LOOKS AFTER THE VIEW and this window is out of sight.
		if (!docked_) {
			// THE PLUGIN'S WINDOW STANDS ABOVE EVERYTHING WE DRAW, so it steps aside while the head's menu is open.
			if (const bool menu = menuOpenFor(*shell_->panel); menu != asideForMenu_) {
				asideForMenu_ = menu;
				window_kind::setChildShown(content_, !menu && !folded_);
				shell_->panel->redraw();
			}
			window_kind::handKeyboardBack(native_, content_);
			// ANOTHER SCREEN: the window took a scale of its own, or is to be drawn at another; it is sized and laid out again.
			if (const float drawn = window_kind::scaleOf(*shell_->window), want = window_kind::drawScaleFor(native_, editorScale_, owner_);
			    want != scale_ || (drawn > 0.0f && drawn != want)) {
				setContentSize(width_, height_);
			}
		}
		// LAST: what it delivers may close this frame, so only the shell is touched afterwards. Never inside itself.
		if (Shell* shell = shell_.get(); shell->window->window() != nullptr && !shell->delivering) {
			shell->delivering = true;
			++deliveries();
			shell->window->window()->processPluginFdEvents();
			--deliveries();
			shell->delivering = false;
		}
	}
	bool pixelAt(int x, int y, uint32_t* rgb) const override { return window_kind::pixelAt(native_, x, y, rgb); }

	[[nodiscard]] PluginWindowFacts facts() const {
		window_kind::Facts f;
		(void)window_kind::facts(native_, &f);
		return { shell_->panel.get(), static_cast<int>(std::lround(shell_->panel->width() * scale_)), f.width, docked_ ? panel_ : 0u, standsIn_, folded_, f.height };
	}

	//--------//
	// Docked //
	//--------//

	/// THE HEAD OFFERS TO GO IN: its mark, pointing back, as a detached panel of ours has it.
	void offerDock() {
		if (!offered_) {
			offered_ = true;
			shell_->panel->setDetachAction([this] { asked_ = true; });
			shell_->panel->setDetached(true);
		}
	}
	[[nodiscard]] bool takeDockAsked() { return std::exchange(asked_, false); }
	[[nodiscard]] bool dockedIn(const ExpandedOverlay& overlay) const { return docked_ && overlay_ == &overlay; }
	[[nodiscard]] uint64_t dockedPanel() const { return panel_; }
	[[nodiscard]] const std::shared_ptr<DockLink>& link() const { return link_; }
	/// Whether `editor` is the window above which this opened, or the one it was last docked in.
	[[nodiscard]] bool follows(uint64_t editor) const { return owner_ == editor || (docked_ && link_->editor == editor); }
	void dock(ExpandedOverlay& overlay, uint64_t editor) {
		setFolded(false); // the panel it goes into folds on its own account, and the view stands in it at its size
		if (!putAway_) {
			(void)window_kind::position(native_, &keptX_, &keptY_);
		}
		window_kind::hide(native_);
		docked_ = true;
		away_ = false;
		overlay_ = &overlay;
		link_->editor = editor;
		panel_ = overlay.show(std::make_unique<PluginDockView>(link_));
	}

	const PluginWindowHead& head() const override { return head_; }
	void viewSize(int* width, int* height) const override {
		*width = contentW();
		*height = contentH();
	}
	bool glowing(uint32_t* rgb) const override {
		*rgb = shell_->glow->rgb;
		return shell_->glow->on;
	}
	bool away() const override { return away_; }
	bool standIn(uint64_t editor, int x, int y, bool shown) override {
		if (!window_kind::exists(content_)) {
			return false;
		}
		bool moved = false;
		if (standsIn_ != editor) {
			window_kind::setChildShown(content_, false);
			if (!window_kind::moveChild(content_, editor, x, y)) {
				return false;
			}
			standsIn_ = editor;
			moved = true;
		}
		if (moved || x != atX_ || y != atY_) {
			atX_ = x;
			atY_ = y;
			window_kind::placeChild(content_, x, y, contentW(), contentH());
		}
		if (moved || shown != standShown_) {
			standShown_ = shown;
			window_kind::setChildShown(content_, shown);
		}
		if (shown) {
			window_kind::handKeyboardBack(content_, content_);
		}
		return true;
	}
	void undock(bool byHand) override {
		comeHome();
		const bool wasAway = away_;
		docked_ = false;
		away_ = false;
		overlay_ = nullptr;
		panel_ = 0;
		if (byHand) {
			if (callbacks_.closeRequested != nullptr) {
				callbacks_.closeRequested(callbacks_.ctx);
			}
		}
		else if (shown_ && !wasAway) {
			window_kind::setTransient(native_, owner_);
			window_kind::raise(native_);
			window_kind::moveTo(native_, keptX_, keptY_);
		}
		else if (shown_) {
			putAway_ = true; // it comes out when the editor is back
		}
	}

	void setFolded(bool folded) {
		if (folded == folded_) {
			return;
		}
		folded_ = folded;
		shell_->panel->setFolded(folded);
		shell_->glow->folded = folded;
		if (docked_ || standsIn_ != 0) {
			return; // the panel it is docked in is its head now
		}
		window_kind::setChildShown(content_, !folded && !asideForMenu_);
		window_kind::resize(*shell_->window, fullWidth(), fullHeight());
		layOut();
	}
	[[nodiscard]] bool folded() const { return folded_; }

private:
	/// The view back in this window, under its head.
	void comeHome() {
		if (standsIn_ == 0) {
			return;
		}
		standsIn_ = 0;
		asideForMenu_ = false;
		if (window_kind::exists(content_)) {
			window_kind::setChildShown(content_, false);
			if (window_kind::moveChild(content_, native_, padPx(), titlePx())) {
				window_kind::setChildShown(content_, !folded_);
			}
		}
	}

	[[nodiscard]] int padPx() const { return static_cast<int>(std::lround(ExpandedOverlay::kPanelPad * scale_)); }
	[[nodiscard]] int titlePx() const { return static_cast<int>(std::lround(ExpandedOverlay::kTitleHeight * scale_)); }
	/// The plugin's editor in the window's pixels (its own size is in points where the platform speaks them).
	[[nodiscard]] int contentW() const { return static_cast<int>(std::lround(width_ * window_kind::pixelsPerPluginUnit(native_))); }
	[[nodiscard]] int contentH() const { return static_cast<int>(std::lround(height_ * window_kind::pixelsPerPluginUnit(native_))); }
	[[nodiscard]] int fullWidth() const { return contentW() + 2 * padPx(); }
	/// A folded window is its head alone.
	[[nodiscard]] int fullHeight() const { return folded_ ? titlePx() : contentH() + titlePx() + padPx(); }
	/// THE HEAD AND THE GLOW OVER THE WHOLE WINDOW, from the size the window is to be: logical units at the editor's scale, set every time (a scale change moves
	/// nothing logical).
	void layOut() {
		if (shell_ == nullptr || shell_->window == nullptr) {
			return;
		}
		window_kind::applyScale(*shell_->window, scale_, fullWidth(), fullHeight());
		const float w = static_cast<float>(fullWidth()) / scale_;
		const float h = static_cast<float>(fullHeight()) / scale_;
		shell_->panel->setBounds(0.0f, 0.0f, w, h);
		shell_->glow->setBounds(0.0f, 0.0f, w, h);
		shell_->panel->redraw();
		shell_->glow->redraw();
	}

	uint64_t owner_ = 0;
	PluginWindowHead head_;
	std::shared_ptr<DockLink> link_ = std::make_shared<DockLink>();
	/// Docking: whether the head offers it and was pressed; docked, in which layer's panel; the editor window the view stands in now (0: in this one) and
	/// where; and whether the editor is out of sight.
	bool offered_ = false;
	bool asked_ = false;
	bool docked_ = false;
	bool away_ = false;
	bool standShown_ = false;
	ExpandedOverlay* overlay_ = nullptr; ///< compared, never followed
	uint64_t panel_ = 0;
	uint64_t standsIn_ = 0;
	int atX_ = 0;
	int atY_ = 0;
	/// Whose window this is: what an offer of a menu is matched by.
	const backplane::DeviceHost* host_ = nullptr;
	DeviceInstanceId device_ = kNoInstance;
	bool menuShown_ = false;
	bool asideForMenu_ = false;
	bool shown_ = false;
	bool putAway_ = false;
	/// FOLDED: the head alone, the plugin's view hidden (not destroyed: the plugin runs on, and its size is what `width_` and `height_` still say). Asked by the head's
	/// double-click, done on the next beat. The window's place is not touched either way; it opens again at the size it had.
	bool folded_ = false;
	bool foldAsked_ = false;
	int keptX_ = 0;
	int keptY_ = 0;
	/// The editor's scale, and the scale this window is drawn at (`window_kind::drawScaleFor`: on another screen they may differ).
	float editorScale_ = 1.0f;
	float scale_ = 1.0f;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
	std::unique_ptr<Shell> shell_;
	uint64_t native_ = 0;
	uint64_t content_ = 0;
	bool dragging_ = false;
	bool inDispatch_ = false;
	int grabX_ = 0;
	int grabY_ = 0;
	int fromX_ = 0;
	int fromY_ = 0;
};

} // namespace

hosting::PluginFrameMaker pluginWindowMaker(PluginWindowHead head) {
	if (!window_kind::available()) {
		return {};
	}
	return [head = std::move(head)](uint64_t transientFor, const std::string&, uint32_t width, uint32_t height, double scale) -> std::unique_ptr<hosting::PluginFrame> {
		releaseRetiredPluginWindows();
		auto frame = std::make_unique<PluginWindowFrame>(head, transientFor, width, height, scale);
		if (!frame->made()) {
			return nullptr;
		}
		return frame;
	};
}

void releaseRetiredPluginWindows() {
	if (deliveries() == 0) {
		retired().clear();
	}
}

void offerPluginWindowMenu(const backplane::DeviceHost* host, DeviceInstanceId device, const std::shared_ptr<PluginWindowMenu>& menu) {
	for (PluginWindowFrame* frame : standing()) {
		frame->offerMenu(host, device, menu);
	}
}

void hidePluginWindows(uint64_t owner) {
	for (PluginWindowFrame* frame : standing()) {
		if (owner != 0 && frame->follows(owner)) {
			frame->putAway();
		}
	}
}

void showPluginWindows(uint64_t owner) {
	for (PluginWindowFrame* frame : standing()) {
		if (owner != 0 && frame->follows(owner)) {
			frame->bringBack();
		}
	}
}

void dockPluginWindows(uint64_t editor, ExpandedOverlay& overlay) {
	if (editor == 0 || !window_kind::canMoveChild()) {
		return;
	}
	std::vector<uint64_t> ours = overlay.detachedWindowIds(); // a card in a panel that left the editor opens above that panel
	ours.push_back(editor);
	for (PluginWindowFrame* frame : standing()) {
		if (frame->dockedIn(overlay)) {
			frame->link()->editor = editor; // an editor that made its window again
			continue;
		}
		if (std::find(ours.begin(), ours.end(), frame->owner()) == ours.end()) {
			continue;
		}
		frame->offerDock();
		if (frame->takeDockAsked()) {
			// ONE AT A TIME. Closing a panel and showing one destroy no frame, so the list stands.
			for (const PluginWindowFrame* other : standing()) {
				if (other->dockedIn(overlay)) {
					overlay.dismiss(other->dockedPanel());
				}
			}
			frame->dock(overlay, editor);
		}
	}
}

namespace {

uint64_t ownerIdOf(const visage::ApplicationWindow* editor) {
	return editor != nullptr && editor->window() != nullptr ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(editor->window()->nativeHandle())) : 0;
}

} // namespace

std::vector<uint64_t> pluginWindowIds(const visage::ApplicationWindow* editor) {
	const uint64_t owner = ownerIdOf(editor);
	std::vector<uint64_t> ids;
	for (const PluginWindowFrame* frame : standing()) {
		if (owner != 0 && frame->follows(owner) && frame->windowId() != 0) {
			ids.push_back(frame->windowId());
		}
	}
	return ids;
}

void hidePluginWindows(const visage::ApplicationWindow* editor) { hidePluginWindows(ownerIdOf(editor)); }

void showPluginWindows(const visage::ApplicationWindow* editor) { showPluginWindows(ownerIdOf(editor)); }

void dockPluginWindows(const visage::ApplicationWindow* editor, ExpandedOverlay& overlay) { dockPluginWindows(ownerIdOf(editor), overlay); }

PluginWindowFacts pluginWindowFacts(const hosting::PluginFrame* frame) {
	const auto* ours = dynamic_cast<const PluginWindowFrame*>(frame);
	return ours != nullptr ? ours->facts() : PluginWindowFacts {};
}

} // namespace feathers::ui
