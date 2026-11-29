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

#include "plugin/ui/file_dialog.h"

#include <visage/ui.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

// THE SETTINGS SCREEN (backlog LG: "settings screen and a setting in there to tweak
// the color centers"; 2026-10-05: "we can also put an about/settings screen on a logo click").
//
// ONE SCREEN, TWO PARTS, over a scrim that covers the whole editor:
//
//     +----------------------------------------------------------------+
//     | FEATHERS  settings                                          ×  |
//     |----------------------------------------------------------------|
//     | UI SCALE                            | ABOUT                    |
//     | [100|113|125|138|150|175|200]       | Feathers 0.1.0           |
//     | TOOLTIPS                            | build 1a2b3c4d5e6f       |
//     | [ BRIEF | FULL ]                    | Owlet Records            |
//     |   ...                               | DEBUG OPTIONS            |
//     |                                     | REPAINT [PARTIAL|EVERY.] |
//     |                                     | (diagnostic: frame times)|
//     | CHROME HUE                    +120° |                          |
//     | [=========hue ramp====|=========]   | CREDITS                  |
//     | -180°          0            +180°   | (from THIRD-PARTY-       |
//     | ACCENT HUE                     +45° |  NOTICES.md, generated)  |
//     | [=======accent ramp=|===========]   |                          |
//     | -180°          0            +180°   |                          |
//     | [swatches: what each strip turns]   |                          |
//     +----------------------------------------------------------------+
//
// THE TWO HUES COMPOSE (`chrome_hue.h`): Chrome Hue turns everything chrome; Accent Hue turns the role
// family (accent, value, modulation) further, so the roles sit at chrome + accent. Each strip is painted
// in the accent its x would give, with the other strip's offset as it stands.
//
// EVERY CHOICE IS ON THE FACE BEFORE IT IS APPLIED (CLAUDE.md: a multivalue toggle is an antipattern):
// the scale's seven rungs and the tooltip detail's two are segments, and the hue strip is painted in the
// accent AT EACH OFFSET it would choose, so the strip is a picture of the choice.
//
// WHAT IT HOLDS IS PER-USER AND NEVER IN THE PATCH: every setting here lives in the editor prefs
// (`editor_prefs.h`). The screen owns none of it — the UI scale is asked for and told through the two
// functions below (the editor owns the window and the file); the tooltip detail and the chrome hue are
// process-global (`tooltip.h`, `chrome_hue.h`) and their watches write the prefs and repaint.
//
// Closed by the × or a click on the scrim outside the panel. Both editors hold one and show it from the
// Libra mark: Feathers' header, and the rack's macro row.

namespace feathers::ui {

class SettingsScreen : public visage::Frame {
public:
	SettingsScreen();

	void draw(visage::Canvas& canvas) override;
	void mouseDown(const visage::MouseEvent& e) override;
	void mouseDrag(const visage::MouseEvent& e) override;
	void mouseUp(const visage::MouseEvent& e) override;
	void mouseMove(const visage::MouseEvent& e) override;
	void mouseExit(const visage::MouseEvent& e) override;

	//-- THE EDITOR'S ROADS.
	/// The UI scale in force (1.0 = 100 %). Absent, the scale row is not drawn and takes no click.
	std::function<double()> uiScaleNow;
	/// Set the UI scale to a rung of the ladder; the editor applies, persists and says it.
	std::function<void(double scale)> onUiScale;
	/// The screen asks to be closed; the editor hides it.
	std::function<void()> onClose;
	/// Opens the About part's link (the one fixed URL, `kPlugUrl`). Defaults to the OS opener; a case swaps
	/// it for a recorder so a click is tested without a browser. Called with `kPlugUrl`.
	std::function<void(const char* url)> onOpenLink;

	/// The panel's size in logical pixels; it is centred in the frame, and shrinks to the frame less a
	/// margin when the editor is smaller than that.
	static constexpr float kPanelWidth = 600.0f;
	static constexpr float kPanelHeight = 440.0f;

	//-- PLUGIN LOCATIONS: the folders a scan looks in for plugins to host, on a page of their own opened from a row of this screen. The standard folders are listed and cannot be
	// removed; the user's are added with the OS folder chooser and removed with a ×. The editor stores the user's list in its preferences (never in a patch or a preset), so it survives restart.
	/// The editor's road: the user's folders changed (added or removed); store them. The directory itself is told by the screen.
	std::function<void(const std::vector<std::filesystem::path>&)> onPluginFoldersChanged;
	/// ONE FOLDER A SCAN LOOKS IN, as the page words it.
	struct LocationRow {
		std::filesystem::path path;
		bool user = false;
		std::string tag;    ///< "STANDARD" or "YOURS"
		std::string status; ///< "3 plugins", "none found", "missing" or "cannot be read"
	};
	/// THE EDITOR'S ROAD for "Host third-party plugins": the switch changed; store it (`hostPlugins`). The screen itself switches the hosting layer (`hosting::switchHosting`).
	std::function<void(bool on)> onHostPluginsChanged;
	/// ON (0) and OFF (1): whether third-party plugins are hosted at all. Off by default: the scan opens plugin files inside this process.
	visage::Bounds hostPluginsSegmentBounds(int index) const;
	/// "NEW PLUGIN WINDOWS (EXPERIMENTAL)", beside it, only where there is such a switch (`window_kind::switchable`: Windows and macOS): ON (0) and OFF (1),
	/// empty bounds elsewhere. The screen switches the window kind, for the next window opened; the editor stores it.
	std::function<void(bool on)> onNewWindowsChanged;
	visage::Bounds newWindowsSegmentBounds(int index) const;
	/// THE LINE UNDER THE SWITCH.
	static constexpr const char* kHostPluginsHint =
	    "Plugins run inside this process; a faulty one can take the host down. Turning this off stops offering them; ones already loaded stay until their device is removed or the patch is reloaded.";
	[[nodiscard]] static std::vector<LocationRow> locationRows();
	/// A FILE THE SCAN WILL NOT OPEN, as the page words it, above the folders: which and why, with a RETRY of its own; CLEAR ALL empties the list.
	struct BlockedRow {
		std::string path;
		std::string title;  ///< the file's name, then its folder
		std::string reason;
	};
	[[nodiscard]] static std::vector<BlockedRow> blockedRows();
	/// THE PAGE'S STATUS LINE: `kLocationsIntroText` until a scan has run, the directory's progress ("Scanning plugins: N of M files") while one does, then its result.
	static constexpr const char* kLocationsIntroText = "Plugins are found by a scan of these folders and loaded only from them, by name.";
	[[nodiscard]] static std::string locationStatusLine();
	/// REDRAW IF WHAT THE PAGE SHOWS HAS MOVED since it was last drawn or asked (true then). A timer asks while a scan runs.
	bool pollScanStatus();
	/// RETRY the blocklisted file at `row` of `blockedRows()`: off the list, and read by a scan. False for no such row.
	bool retryBlocked(size_t row);
	/// CLEAR ALL: the blocklist emptied, and those files read by a scan.
	void clearBlocked();
	visage::Bounds locationBlockedBounds(size_t row) const;
	visage::Bounds locationRetryBounds(size_t row) const;
	visage::Bounds locationClearBounds() const;
	/// How many blocklisted files the page has room to list.
	[[nodiscard]] size_t blockedRowCapacity() const;
	[[nodiscard]] bool locationsPageShown() const noexcept { return page_ == Page::Locations; }
	void showLocations(bool on);
	/// ADD A FOLDER the chooser answered with (also the case's road): stored, scanned. False for a folder already listed or an empty path.
	bool addPluginFolder(const std::filesystem::path& folder);
	/// REMOVE THE USER'S FOLDER at `row` of `locationRows()`; false for a standard row or none.
	bool removePluginFolder(size_t row);
	/// ASK THE OS FOR A FOLDER (the same chooser the preset folder uses); the answer arrives through `addPluginFolder`.
	void beginAddFolder();
	visage::Bounds pluginLocationsButtonBounds() const;
	visage::Bounds locationRowBounds(size_t row) const;
	visage::Bounds locationRemoveBounds(size_t row) const;
	visage::Bounds locationAddBounds() const;
	visage::Bounds locationRescanBounds() const;
	visage::Bounds locationBackBounds() const;
	/// How many rows the page has room for before it clips.
	[[nodiscard]] size_t locationRowCapacity() const;

	//-- GEOMETRY, public so a case can click what the hand would click rather than guess.
	visage::Bounds panelBounds() const;
	visage::Bounds closeBounds() const;
	/// The UI scale's rungs, one segment each, in ladder order.
	visage::Bounds scaleSegmentBounds(size_t rung) const;
	/// Brief (0) and Full (1).
	visage::Bounds tooltipSegmentBounds(int index) const;
	/// Left (0) and Right (1): which end of a window's header holds its controls (backlog OD).
	visage::Bounds windowSideSegmentBounds(int index) const;
	/// On (0) and Off (1): arps sent to front of chain (`emitters_front.h`).
	visage::Bounds arpsFrontSegmentBounds(int index) const;
	/// DEBUG OPTIONS (compiled under FEATHERS_DEBUG_OPTIONS), in the About column: where its header sits, and REPAINT's
	/// Partial (0) and Every frame (1) — whether every frame repaints the whole window (`full_redraw.h`).
	float debugOptionsTop() const;
	visage::Bounds repaintSegmentBounds(int index) const;
	/// The hue strip: −180° at its left edge, +180° at its right.
	/// The SoundCloud line under "Owlet Records" in the About part (backlog: the shameless plug).
	visage::Bounds plugLinkBounds() const;
	visage::Bounds hueStripBounds() const;
	visage::Bounds hueResetBounds() const;
	/// The offset a point on the strip names, whole degrees, held to the range.
	double hueAt(float x) const;
	/// Where an offset sits on the strip.
	float hueX(double degrees) const;
	/// THE ACCENT HUE's strip, below the chrome hue's, with the same range and mapping.
	visage::Bounds accentStripBounds() const;
	visage::Bounds accentResetBounds() const;
	double accentAt(float x) const;
	float accentX(double degrees) const;

	/// The ladder the scale row offers — `PluginWindow::kUiScaleLadder`.
	static std::span<const double> scaleLadder();

	/// THE REPAINT ROW's explanation, drawn under its segments (the screen has no tooltips).
	static constexpr const char* kRepaintHint =
	    "Repaint the whole window every frame: costs GPU, avoids stale regions; try it if the UI shows leftovers";

	/// The words the About part says, so a case can read them rather than a picture of them.
	static std::string versionLine();
	static std::string buildLine();
	/// THE EDITOR'S FRAME TIMES (`frame_timing.h`) in a FEATHERS_DIAGNOSTIC build; empty, and not drawn, otherwise.
	static std::string frameTimingLine();
	/// WHAT GROWS OVER A SESSION, IF ANYTHING DOES: editor opens, running visage timers, live preference watches, the
	/// tracked-text cache's fill and its misses while full. Compiled in every build; DRAWN only in a diagnostic one.
	static std::string sessionLine();
	/// The process's live preference watches (chrome and accent hue, tooltip detail, window side, arps to front,
	/// repaint): each open editor holds one of each, so the sum is a multiple of the editors open — never more.
	static size_t prefWatchCount();

private:
	void drawSettings(visage::Canvas& canvas, visage::Bounds column);
	void drawAbout(visage::Canvas& canvas, visage::Bounds column);
	void drawSegments(visage::Canvas& canvas, std::span<const std::string> labels, int selected,
	                  const std::function<visage::Bounds(size_t)>& boundsOf);
	visage::Bounds settingsColumn() const;
	visage::Bounds aboutColumn() const;

	void drawHueStrip(visage::Canvas& canvas, const char* caption, visage::Bounds strip, visage::Bounds reset,
	                  double offset, const std::function<uint32_t(double)>& colourAt);

	/// Redraws the About column's frame times twice a second while shown — started only in a diagnostic build.
	visage::EventTimer frameTimingTimer_;

	enum class Page { Main, Locations };
	Page page_ = Page::Main;
	FileDialog fileDialog_;
	void drawLocations(visage::Canvas& canvas);
	visage::Bounds locationsContent() const;
	[[nodiscard]] float blockedHeight() const;
	[[nodiscard]] static std::string locationsSignature();
	visage::EventTimer scanTimer_;
	std::string drawnLocations_;

	enum class Dragging { None, Chrome, Accent };
	Dragging dragging_ = Dragging::None;
	bool linkHovered_ = false;
};

} // namespace feathers::ui
