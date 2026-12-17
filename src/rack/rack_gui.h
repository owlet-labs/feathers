/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

#pragma once

#include "plugin/editor_prefs.h"
#include "plugin/ui/container_presets.h"
#include "plugin/ui/edit_history.h"
#include "plugin/ui/drum_device_expanded.h"
#include "plugin/ui/emitters_front.h"
#include "plugin/ui/full_redraw.h"
#include "plugin/ui/libra_door.h"
#include "plugin/ui/escape_grab.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/assign_report.h"
#include "plugin/ui/escape_stack.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/plugin_window.h"
#include "plugin/ui/rail.h"
#include "plugin/ui/expanded_overlay.h"
#include "plugin/ui/widget_registry.h"
#include "rack/rack_editor.h"
#include "rack/rack_state.h"

#include <algorithm>
#include <utility>
#include <functional>
#include <memory>

// THE RACK'S EDITOR — a `PluginWindow` with a `RackEditor` in it, and almost nothing else.
//
// IT IS SHORT BECAUSE THE WINDOW WAS EXTRACTED FIRST. Everything that goes wrong with a plugin window
// — the Mesa WSI deadlock, the re-entrant `set_parent`, reparent-to-root — is in `PluginWindow` and
// was paid for once, against a real host, by Feathers. This file answers the six `Client` questions
// and holds the contents.
//
// **THAT IS THE ONLY REASON THIS IS SAFE TO WRITE AT ALL.** A second window shell would have been a
// second copy of that knowledge, and its failure mode is not a compile error — it is a host wedging
// on somebody's machine months later.

namespace feathers::ui {
class PresetRootWatch;
class TooltipDetailWatch;
class ChromeHueWatch;
class AccentHueWatch;
class WindowControlsSideWatch;
class SettingsScreen;
}

namespace feathers::rack {

class RackBridge;

class RackGui final : public ui::PluginWindow::Client {
public:
	explicit RackGui(RackBridge& bridge);
	~RackGui() override;

	static bool isAvailable() noexcept { return ui::PluginWindow::isAvailable(); }
	static bool isApiSupported(const char* api, bool isFloating) noexcept {
		return ui::PluginWindow::isApiSupported(api, isFloating);
	}

	bool create(const char* api, bool isFloating) noexcept;
	/// **FEATHERS DRUM** (drum_plugin.h): the window holds the Drum device's own expanded view (its card's controls included) instead of
	/// the chain editor. Set once, by the plugin, before any window.
	void setDrumMode(bool on) noexcept { drum_ = on; }
	/// **FEATHERS RACK** (rack_plugin.h): the window holds the Rack device's own view, as the Drum's does its device's, at the size the
	/// view asks for (it grows with its chains and its mode). Set once, by the plugin, before any window.
	void setRackMode(bool on) noexcept { rack_ = on; }
	/// **THE MODULATOR LANE THE CHAIN AND THE NOTE RACK START WITH** (null: none — the Drum's and the Rack's windows hold a device's own view). The editor shows it in the
	/// macros' pane in place of the macro block, over the bound Macros 8 whose knobs are the plugin's ids 0..7.
	void setLane(class EngineLane* lane) noexcept { lane_ = lane; }
	/// The drum's view, for a venue; null outside Drum mode and before the window.
	ui::ExpandedView* drumViewForTest() noexcept { return drumView_.get(); }
	ui::NotifyTray* deviceTrayForTest() noexcept { return deviceTray_.get(); }
	/// WHAT THE EDITOR'S ADD MENU OFFERS (`RackEditor::offerFilter`), handed to each editor this builds — the Note Rack's narrowing.
	std::function<bool(const device::Descriptor&)> offerFilter;
	void destroy() noexcept;
	/// The windows this editor opened (hosted plugins' editors) go out of sight with it and come back with it.
	void hideHostedWindows() noexcept;
	void showHostedWindows() noexcept;
	bool setParent(const clap_window* window) noexcept;
	bool hasWindow() const noexcept { return window_.hasWindow(); }
	/// What the X server answered the last embed or detach (backlog GQ), and the rebuilds a host's early container
	/// destroy has cost (backlog GP) — see `PluginWindow`.
	const ui::PluginWindow::XReport& lastXReport() const noexcept { return window_.lastXReport(); }
	int windowRebuilds() const noexcept { return window_.rebuilds(); }
	bool setScale(double scale) noexcept { return window_.setScale(scale); }
	bool adjustSize(uint32_t* w, uint32_t* h) const noexcept { return window_.adjustSize(w, h); }
	bool setSize(uint32_t w, uint32_t h) noexcept { return window_.setSize(w, h); }
	bool getSize(uint32_t* w, uint32_t* h) const noexcept;

	/// THE HOST HAS TO PUMP THIS EDITOR OR IT NEVER PAINTS — see PluginWindow::processEvents.
	int posixFd() const noexcept { return window_.posixFd(); }
	void processEvents() noexcept { window_.processEvents(); }

	/// HOW THE EDITOR ASKS ITS HOST FOR A SIZE. Installed by the plugin, because only the plugin holds
	/// a `clap_host`. Absent is fine and means the editor never asks — which is what a venue gets.
	/// AND HOW IT ASKS THE HOST TO PROCESS, when a key the editor posted waits for the audio thread (`clap_host::request_process`).
	void setProcessRequester(std::function<void()> request) { requestProcess_ = std::move(request); }
	void setResizeRequester(std::function<void(uint32_t, uint32_t)> request) {
		requestResize_ = std::move(request);
	}

	/// THE ASSEMBLED SURFACE, for a venue. `Gui::root()` is the same seam and exists for the same
	/// reason: a test that reached into the window for the editor would be finding a frame rather than
	/// the one this class actually built.
	RackEditor* editorForTest() noexcept { return editor_.get(); }
	/// The rack plugin's own preset browser, or null with no editor (backlog QC's cases read its face).
	ui::PresetBrowser* presetBrowserForTest() noexcept { return presets_.browser.get(); }
	/// The editor's modulation state, which outlives every close with the editor (backlog KS).
	ui::ModState& modForTest() noexcept { return mod_; }
	/// Test seam for the Alt pause poll (`ui::pollAltPause`): stands in for the window's live modifier read.
	void setModifierProbeForTest(int (*probe)()) noexcept { modifierProbe_ = probe; }
	/// Frames told by the last tick's Alt poll (zero when the flag did not move).
	size_t altPauseFramesForTest() const noexcept { return altPauseFrames_; }
	/// The global UI scale in force (backlog EJ) — the same preference Feathers' editor reads.
	double uiScaleForTest() const noexcept { return window_.uiScale(); }
	void setUiScaleForTest(double scale) { setUiScale(scale); }
	double contentScaleForTest() const noexcept { return window_.contentScaleForTest(); }
	/// The window the editor is IN, for a case asking whether a frame reached the live window (backlog GP).
	const visage::ApplicationWindow* appForTest() const noexcept { return window_.app(); }
	/// THE SETTINGS SCREEN (backlog LG), opened from the Libra mark at the head of the macro row.
	ui::SettingsScreen* settingsForTest() noexcept { return settings_.get(); }
	ui::LibraDoor* drumDoorForTest() noexcept { return drumDoor_.get(); }

	/// SAY A LOAD'S REFUSALS, if there is a surface to say them on.
	///
	/// QUEUED WHEN THERE IS NOT. A patch is loaded long before an editor exists — that is the usual
	/// order, not an edge case — so a refusal that could only be said to an open editor would be a
	/// refusal nobody ever hears. It is held and said on the next open.
	///
	/// **THE WHOLE LOAD REPORT SINCE BACKLOG JF** (`LoadReport`), of which the refused routes are one kind;
	/// one tray line, `loadReportLine`'s.
	void sayLoadReport(const LoadReport& report);

	/// THE CHAIN CHANGED — rebuild the card stack. Called by the plugin when a device is added or
	/// removed, because the editor cannot see the engine's verbs from here.
	void syncCards();

	// ui::PluginWindow::Client
	void layout() override;
	void tick() override;
	/// THE LANE'S HEIGHT PLUS THE CANVAS'S — the canvas is a band above the macros, room the editor
	/// asks the host for, not room taken from the lane. Before
	/// the editor exists the canvas is open, which is its default, so the first size a host is told
	/// already has it.
	uint32_t logicalWidth() const override { return rack_ ? std::max(rackViewSize().first, kRackWidth) : drum_ ? kDrumWidth : RackEditor::kWidth; }
	uint32_t logicalHeight() const override {
		return rack_ ? std::max(rackViewSize().second, kRackHeight) : drum_ ? kDrumHeight : RackEditor::kHeight + canvasExtent();
	}
	/// THE RACK WINDOW OPENS AT A WORKING SIZE (its view's own minimum is a closed strip), and is never smaller than the view asks.
	static constexpr uint32_t kRackWidth = 0;
	static constexpr uint32_t kRackHeight = 600;
	static constexpr uint32_t kRackHeader = 30;
	uint32_t minimumWidth() const override { return rack_ ? rackViewSize().first : drum_ ? kDrumWidth : RackEditor::kWidth; }
	uint32_t minimumHeight() const override {
		return rack_ ? rackViewSize().second : drum_ ? kDrumHeight : RackEditor::kHeight + canvasExtent();
	}
	/// THE RACK VIEW'S OWN MINIMUM (it moves with the chains and the mode), or a first guess before the window exists.
	[[nodiscard]] std::pair<uint32_t, uint32_t> rackViewSize() const;
	/// THE DRUM WINDOW'S SIZE: its view's own (a column of fixed width, and the height its content needs).
	static constexpr uint32_t kDrumWidth = static_cast<uint32_t>(ui::DrumDeviceExpanded::kWidth);
	/// THE STRIP ABOVE THE DRUM VIEW that holds the Libra mark (Settings), the Chain header's door.
	static constexpr uint32_t kDrumHeaderHeight = 30;
	static constexpr uint32_t kDrumHeight = static_cast<uint32_t>(ui::DrumDeviceExpanded::kMinimumHeight) + kDrumHeaderHeight;
	uint32_t canvasExtent() const noexcept {
		if (drum_ || rack_) {
			return 0; // no canvas
		}
		if (editor_ != nullptr) {
			return static_cast<uint32_t>(editor_->canvasExtent());
		}
		// BEFORE THE EDITOR EXISTS, the canvas is as a fresh one is: folded (the strip) by default.
		// Open, it is the band a fresh editor's canvas opens at: `kExtent` under the lane's cap (`defaultExtent`).
		return static_cast<uint32_t>(ui::ExpandedCanvas::kDefaultCollapsed
		                                 ? ui::Rail::kCollapsedWidth
		                                 : std::min(ui::ExpandedCanvas::kExtent,
		                                            static_cast<float>(RackEditor::kHeight) * ui::ExpandedCanvas::kMaxShare));
	}
	void requestResize(uint32_t width, uint32_t height) override;
	/// THE WINDOW WAS REBUILT (backlog GP): the same handlers `create` hangs on the first one.
	void windowRebuilt(visage::ApplicationWindow& app) override { installWindowHandlers(app); }

private:
	/// THE HANDLERS THE RACK HANGS ON ITS WINDOW — the background and the UI-scale keys — at the first build and on a
	/// rebuilt window alike.
	void installWindowHandlers(visage::ApplicationWindow& app);

	/// THE SYSTEM CLIPBOARD ROAD (`ui::bindOsClipboard`), held while the window is open.
	void holdClipboard() noexcept;
	void releaseClipboard() noexcept;
	bool clipboardBound_ = false;

	/// **THE EDITOR'S HOST, OWNED BY THE PLUGIN.** In 1a this class owned the bridge, because a
	/// forwarder needs nothing more. The mirrors moved ownership up: they are published from
	/// `process`, and this class does not exist between editor closes. So the plugin owns it and hands
	/// it here — Feathers' shape exactly, where `ParamBridge` outlives every editor.
	///
	/// **AND THE RACK'S UI NOW NAMES THE ENGINE NOWHERE AT ALL** (AS 1a's guarantee, widened).
	RackBridge& bridge_;
	class EngineLane* lane_ = nullptr;
	ui::ModState mod_;
	int (*modifierProbe_)() = nullptr;
	size_t altPauseFrames_ = 0;
	ui::EditHistory history_;
	/// DRUM MODE: the view of the one device. After `mod_` and `history_`, which it holds, and before the window, so it goes first.
	bool drum_ = false;
	bool rack_ = false;
	ui::WidgetRegistry registry_;
	std::unique_ptr<ui::ExpandedView> drumView_;
	DeviceInstanceId drumShown_ = kNoInstance;
	void buildDrumView();
	/// The view under the header row (the Rack plugin's), or filling the window (the Drum's).
	void layoutDeviceView();
	/// THE RACK PLUGIN'S HEADER ROW: the Racks browser the view owns, lent to the window (not owned here).
	visage::Frame* rackHeader_ = nullptr;
	/// THE PLUGIN'S PRESET BROWSER (backlog OU), lent to the editor — declared BEFORE it, so the editor goes first.
	ui::ContainerPresets presets_;
	std::unique_ptr<RackEditor> editor_;
	/// ASSIGN MODE ON THE EDITOR'S ESC STACK (backlog NN). After `editor_`, whose layers hold the stack, so it
	/// comes off first.
	ui::ArmEscape armEscape_;
	/// WHERE ASSIGNING STANDS, TOLD TO THE BRIDGE for a hosted device that asks, and the history its route is recorded in.
	ui::AssignReport<RackBridge> assignReport_;
	/// THE SETTINGS SCREEN'S ENTRY on the same stack, while it shows.
	ui::EscapeTicket settingsEscape_;
	ui::PluginWindow window_ { *this };
	/// ESCAPE WHILE A MODE IS OPEN, from outside the editor's window. After `window_`, which it asks about.
	ui::EscapeGrab escapeGrab_;
	/// The desk's preferences — read for the global UI scale at create, written when a key steps it.
	EditorPrefs prefs_;
	/// Keeps the chosen preset root in `prefs_` — a device panel in this rack may be where it was chosen,
	/// and a panel has no prefs (`preset_browser.h`). After `prefs_`, so it goes first.
	std::unique_ptr<ui::PresetRootWatch> presetRootWatch_;
	/// Keeps the tooltip detail in `prefs_` (`tooltip_prefs.h`). After `prefs_`, so it goes first.
	std::unique_ptr<ui::TooltipDetailWatch> tooltipDetailWatch_;
	/// Keeps the chrome hue in `prefs_` and repaints this editor when it moves (`chrome_hue_prefs.h`, backlog LG).
	std::unique_ptr<ui::ChromeHueWatch> chromeHueWatch_;
	/// The same for the ACCENT HUE, the second axis.
	std::unique_ptr<ui::AccentHueWatch> accentHueWatch_;
	/// Keeps the window-controls side in `prefs_` (`window_controls_side_prefs.h`, backlog OD).
	std::unique_ptr<ui::WindowControlsSideWatch> windowControlsSideWatch_;
	std::unique_ptr<ui::EmittersFrontWatch> emittersFrontWatch_; ///< arps sent to front of chain
	std::unique_ptr<ui::FullRedrawWatch> fullRedrawWatch_; ///< repaint partial or every frame (`full_redraw.h`)
	/// THE SETTINGS SCREEN, built with the editor and hidden until the door opens it. Hidden rather than
	/// destroyed on close, because the close arrives from inside its own mouse handler.
	std::unique_ptr<ui::SettingsScreen> settings_;
	/// The Drum window's Libra mark; null in the Chain, whose editor holds its own door.
	std::unique_ptr<ui::LibraDoor> drumDoor_;
	/// THE DEVICE-ROOTED WINDOWS' OWN SINK (Drum, Rack: no chain editor, so no editor tray): the value popup of the view's controls says here. Null in the Chain's window.
	std::unique_ptr<ui::NotifyTray> deviceTray_;
	void buildSettings(visage::ApplicationWindow& app);
	/// Apply, persist and say a UI scale — the keys' road and the settings screen's, one place.
	void setUiScale(double next);
	void openSettings();
	std::function<void(uint32_t, uint32_t)> requestResize_;
	std::function<void()> requestProcess_;
	LoadReport pending_ {};
};

} // namespace feathers::rack
