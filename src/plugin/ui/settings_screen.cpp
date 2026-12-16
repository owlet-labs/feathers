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

#include "plugin/ui/settings_screen.h"

#include "hosting/hosting_prefs.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "plugin/event_log.h"
#include "plugin/ui/chrome_hue.h"
#include "plugin/ui/emitters_front.h"
#include "plugin/ui/frame_timing.h"
#include "plugin/ui/full_redraw.h"
#include "plugin/ui/open_url.h"
#include "plugin/ui/plugin_window.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/tooltip.h"
#include "plugin/ui/window_controls_side.h"
#include "plugin/ui/window_kind.h"

#include <feathers/credits.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#ifndef FEATHERS_VERSION
#define FEATHERS_VERSION "dev"
#endif

namespace feathers::ui {

namespace {

constexpr float kMargin = 12.0f;     ///< the least room left round the panel when the editor is small
constexpr float kHeadHeight = 40.0f;
constexpr float kPad = 18.0f;
constexpr float kCaptionHeight = 14.0f;
constexpr float kRowHeight = 22.0f;
constexpr float kRowGap = 14.0f;
constexpr const char* kPlugText = "soundcloud.com/greatowlmusic";
constexpr float kStripHeight = 18.0f;
constexpr float kSettingsShare = 0.58f; ///< the settings column's share of the panel's width
constexpr float kTooltipSegmentWidth = 64.0f;
constexpr float kNewWindowsOffset = 288.0f; ///< the plugin page's second switch, right of the first
constexpr float kRepaintSegmentWidth = 92.0f; ///< "EVERY FRAME" needs more than a 64 px segment
constexpr float kResetWidth = 48.0f;
constexpr float kSwatch = 12.0f;

std::string signedDegrees(double degrees) {
	const long whole = std::lround(degrees);
	return (whole > 0 ? "+" : "") + std::to_string(whole) + "\xc2\xb0";
}

} // namespace

SettingsScreen::SettingsScreen() {
	onOpenLink = [](const char* url) { (void)openInBrowser(url); };
	frameTimingTimer_.onTimerCallback() = [this] {
		if (isVisible()) {
			redraw();
		} else {
			frameTimingTimer_.stopTimer();
		}
	};
	scanTimer_.onTimerCallback() = [this] {
		// ASKED BEFORE THE POLL, so the tick that sees the scan over has delivered its result.
		const bool running = hosting::pluginDirectory().scanProgress().running;
		if (isVisible() && page_ == Page::Locations) {
			(void)pollScanStatus();
		}
		if (!running || !isVisible() || page_ != Page::Locations) {
			scanTimer_.stopTimer();
		}
	};
}

size_t SettingsScreen::prefWatchCount() {
	return chromeHueWatchCount() + accentHueWatchCount() + tooltipDetailWatchCount()
	       + window_controls_detail::watches().size() + emitters_front_detail::watches().size()
	       + full_redraw_detail::watches().size();
}

std::string SettingsScreen::sessionLine() {
	char text[256];
	std::snprintf(text, sizeof text,
	              "session: opens %llu, timers %zu, watches %zu, text cache %zu/%zu (measures %llu, evictions %llu)",
	              static_cast<unsigned long long>(frameTiming().editorOpens), visage::EventManager::instance().timerCount(),
	              prefWatchCount(), trackedTextCacheSize(), trackedTextCacheCapacity(),
	              static_cast<unsigned long long>(trackedTextMeasures()),
	              static_cast<unsigned long long>(trackedTextEvictions()));
	return text;
}

std::string SettingsScreen::frameTimingLine() {
#ifdef FEATHERS_DIAGNOSTIC
	return frameTiming().summary() + "; " + sessionLine();
#else
	return {};
#endif
}

visage::Bounds SettingsScreen::plugLinkBounds() const {
	const visage::Bounds column = aboutColumn();
	const float y = column.y() + kCaptionHeight + 2.0f + 45.0f;
	const float w = std::min(column.width(), trackedWidth(font(kReadoutSize), kPlugText, 0.0f) + 2.0f);
	return { column.x(), y, w, 15.0f };
}

void SettingsScreen::mouseMove(const visage::MouseEvent& e) {
	const bool over = isVisible() && plugLinkBounds().contains(e.position);
	if (over != linkHovered_) {
		linkHovered_ = over;
		setCursorStyle(over ? visage::MouseCursor::Pointing : visage::MouseCursor::Arrow);
		redraw();
	}
}

void SettingsScreen::mouseExit(const visage::MouseEvent&) {
	if (linkHovered_) {
		linkHovered_ = false;
		setCursorStyle(visage::MouseCursor::Arrow);
		redraw();
	}
}

std::span<const double> SettingsScreen::scaleLadder() {
	return PluginWindow::kUiScaleLadder;
}

std::string SettingsScreen::versionLine() {
	return std::string("Feathers ") + FEATHERS_VERSION;
}

std::string SettingsScreen::buildLine() {
	return std::string("build ") + eventlog::buildSha();
}

visage::Bounds SettingsScreen::panelBounds() const {
	const float w = std::max(0.0f, std::min(kPanelWidth, width() - 2.0f * kMargin));
	const float h = std::max(0.0f, std::min(kPanelHeight, height() - 2.0f * kMargin));
	return { std::round((width() - w) * 0.5f), std::round((height() - h) * 0.5f), w, h };
}

visage::Bounds SettingsScreen::closeBounds() const {
	const visage::Bounds panel = panelBounds();
	// THE × FOLLOWS THE WINDOW-CONTROLS SIDE like every window's (backlog OD).
	const float x = windowControlsSide() == WindowControlsSide::Left ? panel.x() : panel.right() - kHeadHeight;
	return { x, panel.y(), kHeadHeight, kHeadHeight };
}

visage::Bounds SettingsScreen::settingsColumn() const {
	const visage::Bounds panel = panelBounds();
	const float w = panel.width() * kSettingsShare;
	return { panel.x() + kPad, panel.y() + kHeadHeight + kPad, w - 2.0f * kPad,
		     panel.height() - kHeadHeight - 2.0f * kPad };
}

visage::Bounds SettingsScreen::aboutColumn() const {
	const visage::Bounds panel = panelBounds();
	const float x = panel.x() + panel.width() * kSettingsShare;
	return { x + kPad, panel.y() + kHeadHeight + kPad, panel.right() - x - 2.0f * kPad,
		     panel.height() - kHeadHeight - 2.0f * kPad };
}

visage::Bounds SettingsScreen::scaleSegmentBounds(size_t rung) const {
	const visage::Bounds column = settingsColumn();
	const float segment = column.width() / static_cast<float>(scaleLadder().size());
	return { column.x() + segment * static_cast<float>(rung), column.y() + kCaptionHeight, segment, kRowHeight };
}

visage::Bounds SettingsScreen::tooltipSegmentBounds(int index) const {
	const visage::Bounds column = settingsColumn();
	const float top = column.y() + 2.0f * (kCaptionHeight) + kRowHeight + kRowGap;
	return { column.x() + kTooltipSegmentWidth * static_cast<float>(index), top, kTooltipSegmentWidth, kRowHeight };
}

visage::Bounds SettingsScreen::windowSideSegmentBounds(int index) const {
	const visage::Bounds column = settingsColumn();
	const float top = column.y() + 3.0f * kCaptionHeight + 2.0f * kRowHeight + 2.0f * kRowGap;
	return { column.x() + kTooltipSegmentWidth * static_cast<float>(index), top, kTooltipSegmentWidth, kRowHeight };
}

visage::Bounds SettingsScreen::arpsFrontSegmentBounds(int index) const {
	const visage::Bounds column = settingsColumn();
	const float top = column.y() + 4.0f * kCaptionHeight + 3.0f * kRowHeight + 3.0f * kRowGap;
	return { column.x() + kTooltipSegmentWidth * static_cast<float>(index), top, kTooltipSegmentWidth, kRowHeight };
}

visage::Bounds SettingsScreen::hostPluginsSegmentBounds(int index) const {
	// ON THE PLUGIN PAGE, at the top (the main page has no room for it in the editor's smallest window: one button there opens the page).
	const visage::Bounds c = locationsContent();
	return { c.x() + kTooltipSegmentWidth * static_cast<float>(index), c.y() + 40.0f + kCaptionHeight, kTooltipSegmentWidth, kRowHeight };
}

visage::Bounds SettingsScreen::newWindowsSegmentBounds(int index) const {
	if (!window_kind::switchable()) {
		return {};
	}
	const visage::Bounds host = hostPluginsSegmentBounds(index);
	return { host.x() + kNewWindowsOffset, host.y(), host.width(), host.height() };
}

visage::Bounds SettingsScreen::pluginLocationsButtonBounds() const {
	// IN THE ABOUT COLUMN, under the plug link: one button to the third-party plugin page (the switch, the folders, the blocklist).
	const visage::Bounds column = aboutColumn();
	return { column.x(), column.y() + kCaptionHeight + 2.0f + 4.0f * 15.0f + 16.0f, std::min(column.width(), 170.0f), kRowHeight };
}

float SettingsScreen::debugOptionsTop() const {
	// Under the About part's four lines (version, build, label, the plug link: 15 px each, after a caption) and a gap:
	// see drawAbout.
	const visage::Bounds column = aboutColumn();
	return column.y() + kCaptionHeight + 2.0f + 4.0f * 15.0f + 16.0f + kRowHeight + kRowGap; // under the plugin-page button
}

visage::Bounds SettingsScreen::repaintSegmentBounds(int index) const {
	const visage::Bounds column = aboutColumn();
	const float top = debugOptionsTop() + 2.0f * kCaptionHeight + 4.0f;
	const float width = std::min(kRepaintSegmentWidth, column.width() * 0.5f);
	return { column.x() + width * static_cast<float>(index), top, width, kRowHeight };
}

visage::Bounds SettingsScreen::hueStripBounds() const {
	const visage::Bounds column = settingsColumn();
	const float top = column.y() + 5.0f * kCaptionHeight + 4.0f * kRowHeight + 4.0f * kRowGap;
	return { column.x(), top, column.width() - kResetWidth - 8.0f, kStripHeight };
}

visage::Bounds SettingsScreen::hueResetBounds() const {
	const visage::Bounds strip = hueStripBounds();
	return { strip.right() + 8.0f, strip.y(), kResetWidth, kStripHeight };
}

double SettingsScreen::hueAt(float x) const {
	const visage::Bounds strip = hueStripBounds();
	if (strip.width() <= 0.0f) {
		return 0.0;
	}
	const double t = std::clamp((x - strip.x()) / strip.width(), 0.0f, 1.0f);
	return clampChromeHue(std::round(kChromeHueMin + t * (kChromeHueMax - kChromeHueMin)));
}

float SettingsScreen::hueX(double degrees) const {
	const visage::Bounds strip = hueStripBounds();
	const double t = (clampChromeHue(degrees) - kChromeHueMin) / (kChromeHueMax - kChromeHueMin);
	return strip.x() + static_cast<float>(t) * strip.width();
}

visage::Bounds SettingsScreen::accentStripBounds() const {
	const visage::Bounds hue = hueStripBounds();
	// Below the chrome strip's end labels (12 px under a 2 px gap), a gap, and its own caption.
	return { hue.x(), hue.bottom() + 20.0f + kCaptionHeight, hue.width(), kStripHeight };
}

visage::Bounds SettingsScreen::accentResetBounds() const {
	const visage::Bounds strip = accentStripBounds();
	return { strip.right() + 8.0f, strip.y(), kResetWidth, kStripHeight };
}

double SettingsScreen::accentAt(float x) const {
	const visage::Bounds strip = accentStripBounds();
	if (strip.width() <= 0.0f) {
		return 0.0;
	}
	const double t = std::clamp((x - strip.x()) / strip.width(), 0.0f, 1.0f);
	return clampAccentHue(std::round(kAccentHueMin + t * (kAccentHueMax - kAccentHueMin)));
}

float SettingsScreen::accentX(double degrees) const {
	const visage::Bounds strip = accentStripBounds();
	const double t = (clampAccentHue(degrees) - kAccentHueMin) / (kAccentHueMax - kAccentHueMin);
	return strip.x() + static_cast<float>(t) * strip.width();
}

void SettingsScreen::mouseDown(const visage::MouseEvent& e) {
	const visage::Point p = e.position;
	if (closeBounds().contains(p) || !panelBounds().contains(p)) {
		page_ = Page::Main; // it opens on the main page next time
		if (onClose) {
			onClose();
		}
		return;
	}
	if (page_ == Page::Locations) {
		bool hostChoice = false;
		for (int i = 0; i < 2; ++i) {
			if (hostPluginsSegmentBounds(i).contains(p)) {
				hostChoice = true;
				const bool on = i == 0;
				if (on != hosting::hostingEnabled()) {
					hosting::switchHosting(on);
					if (onHostPluginsChanged) {
						onHostPluginsChanged(on);
					}
				}
				redraw();
			}
		}
		for (int i = 0; i < 2; ++i) {
			if (newWindowsSegmentBounds(i).contains(p)) {
				hostChoice = true;
				const bool on = i == 0;
				if (on != window_kind::switchedOn()) {
					window_kind::setSwitch(on);
					if (onNewWindowsChanged) {
						onNewWindowsChanged(on);
					}
				}
				redraw();
			}
		}
		if (hostChoice) {
			return;
		}
		if (locationBackBounds().contains(p)) {
			showLocations(false);
		}
		else if (locationAddBounds().contains(p)) {
			beginAddFolder();
		}
		else if (locationRescanBounds().contains(p)) {
			hosting::pluginDirectory().rescan();
			redraw();
		}
		else if (locationClearBounds().contains(p) && !hosting::pluginDirectory().blocked().empty()) {
			clearBlocked();
		}
		else {
			const size_t blocked = std::min(hosting::pluginDirectory().blocked().size(), blockedRowCapacity());
			for (size_t i = 0; i < blocked; ++i) {
				if (locationRetryBounds(i).contains(p)) {
					(void)retryBlocked(i);
					return;
				}
			}
			const size_t rows = std::min(locationRows().size(), locationRowCapacity());
			for (size_t i = 0; i < rows; ++i) {
				if (locationRemoveBounds(i).contains(p)) {
					(void)removePluginFolder(i);
					break;
				}
			}
		}
		return;
	}
	if (pluginLocationsButtonBounds().contains(p)) {
		showLocations(true);
		return;
	}
	if (plugLinkBounds().contains(p)) {
		if (onOpenLink) {
			onOpenLink(kPlugUrl);
		}
		return;
	}
	if (uiScaleNow && onUiScale) {
		const std::span<const double> ladder = scaleLadder();
		for (size_t i = 0; i < ladder.size(); ++i) {
			if (scaleSegmentBounds(i).contains(p)) {
				onUiScale(ladder[i]);
				redraw();
				return;
			}
		}
	}
	for (int i = 0; i < 2; ++i) {
		if (tooltipSegmentBounds(i).contains(p)) {
			(void)setTooltipDetail(i == 0 ? TooltipDetail::Brief : TooltipDetail::Full);
			redraw();
			return;
		}
	}
	for (int i = 0; i < 2; ++i) {
		if (windowSideSegmentBounds(i).contains(p)) {
			(void)setWindowControlsSide(i == 0 ? WindowControlsSide::Left : WindowControlsSide::Right);
			redraw();
			return;
		}
	}
	for (int i = 0; i < 2; ++i) {
		if (arpsFrontSegmentBounds(i).contains(p)) {
			(void)setEmittersToFront(i == 0);
			redraw();
			return;
		}
	}
#ifdef FEATHERS_DEBUG_OPTIONS
	for (int i = 0; i < 2; ++i) {
		if (repaintSegmentBounds(i).contains(p)) {
			(void)setFullRedraw(i == 1);
			redraw();
			return;
		}
	}
#endif
	if (hueResetBounds().contains(p)) {
		(void)setChromeHueOffset(kChromeHueDefault);
		redraw();
		return;
	}
	if (hueStripBounds().contains(p)) {
		// A DOUBLE CLICK ON THE STRIP IS THE OTHER WAY HOME, as on every knob in this editor.
		(void)setChromeHueOffset(e.repeatClickCount() >= 2 ? kChromeHueDefault : hueAt(p.x));
		dragging_ = e.repeatClickCount() < 2 ? Dragging::Chrome : Dragging::None;
		redraw();
		return;
	}
	if (accentResetBounds().contains(p)) {
		(void)setAccentHueOffset(kAccentHueDefault);
		redraw();
		return;
	}
	if (accentStripBounds().contains(p)) {
		(void)setAccentHueOffset(e.repeatClickCount() >= 2 ? kAccentHueDefault : accentAt(p.x));
		dragging_ = e.repeatClickCount() < 2 ? Dragging::Accent : Dragging::None;
		redraw();
	}
}

void SettingsScreen::mouseDrag(const visage::MouseEvent& e) {
	if (dragging_ == Dragging::Chrome) {
		(void)setChromeHueOffset(hueAt(e.position.x));
		redraw();
	}
	else if (dragging_ == Dragging::Accent) {
		(void)setAccentHueOffset(accentAt(e.position.x));
		redraw();
	}
}

void SettingsScreen::mouseUp(const visage::MouseEvent&) { dragging_ = Dragging::None; }

void SettingsScreen::drawSegments(visage::Canvas& canvas, std::span<const std::string> labels, int selected,
                                  const std::function<visage::Bounds(size_t)>& boundsOf) {
	if (labels.empty()) {
		return;
	}
	const visage::Bounds first = boundsOf(0);
	const visage::Bounds last = boundsOf(labels.size() - 1);
	// The header's mode switch's idiom: a line-coloured box, the surface inside it, the chosen segment
	// raised with bone type and the rest muted.
	canvas.setColor(kLine);
	canvas.fill(first.x(), first.y(), last.right() - first.x(), first.height());
	canvas.setColor(kSurface);
	canvas.fill(first.x() + 1.0f, first.y() + 1.0f, last.right() - first.x() - 2.0f, first.height() - 2.0f);
	const visage::Font& face = font(kControlSize);
	for (size_t i = 0; i < labels.size(); ++i) {
		const visage::Bounds box = boundsOf(i);
		const bool on = static_cast<int>(i) == selected;
		if (on) {
			canvas.setColor(kSurfaceRaised);
			canvas.fill(box.x() + 1.0f, box.y() + 1.0f, box.width() - 2.0f, box.height() - 2.0f);
		}
		canvas.setColor(on ? kInk : kMuted);
		canvas.text(labels[i], face, visage::Font::kCenter, box.x(), box.y(), box.width(), box.height());
	}
}

void SettingsScreen::drawSettings(visage::Canvas& canvas, visage::Bounds column) {
	const visage::Font& caption = font(kBylineSize);
	const auto captionAt = [&](const char* text, float y) {
		canvas.setColor(kMuted);
		drawTracked(canvas, text, caption, kBylineTracking, column.x(), y, kCaptionHeight);
	};

	// UI SCALE — the ladder's rungs, all on the face.
	if (uiScaleNow) {
		captionAt("UI SCALE", column.y());
		const std::span<const double> ladder = scaleLadder();
		std::vector<std::string> labels;
		int selected = -1;
		const double now = uiScaleNow();
		for (size_t i = 0; i < ladder.size(); ++i) {
			labels.push_back(std::to_string(static_cast<int>(std::lround(ladder[i] * 100.0))) + "%");
			if (std::abs(ladder[i] - now) < 1e-6) {
				selected = static_cast<int>(i);
			}
		}
		drawSegments(canvas, labels, selected, [this](size_t i) { return scaleSegmentBounds(i); });
	}

	// TOOLTIPS — Brief | Full.
	const visage::Bounds brief = tooltipSegmentBounds(0);
	captionAt("TOOLTIPS", brief.y() - kCaptionHeight);
	const std::array<std::string, 2> details { "BRIEF", "FULL" };
	drawSegments(canvas, details, tooltipDetail() == TooltipDetail::Brief ? 0 : 1,
	             [this](size_t i) { return tooltipSegmentBounds(static_cast<int>(i)); });

	// WINDOW CONTROLS — Left | Right: which end of a window's header holds the close, fold and enable.
	const visage::Bounds leftSide = windowSideSegmentBounds(0);
	captionAt("WINDOW CONTROLS", leftSide.y() - kCaptionHeight);
	const std::array<std::string, 2> sides { "LEFT", "RIGHT" };
	drawSegments(canvas, sides, windowControlsSide() == WindowControlsSide::Left ? 0 : 1,
	             [this](size_t i) { return windowSideSegmentBounds(static_cast<int>(i)); });

	// ARPS SENT TO FRONT OF CHAIN — On | Off: where a picked arp lands in a lane or chain.
	const visage::Bounds arpsOn = arpsFrontSegmentBounds(0);
	captionAt("ARPS SENT TO FRONT OF CHAIN", arpsOn.y() - kCaptionHeight);
	const std::array<std::string, 2> arpsFront { "ON", "OFF" };
	drawSegments(canvas, arpsFront, emittersToFront() ? 0 : 1,
	             [this](size_t i) { return arpsFrontSegmentBounds(static_cast<int>(i)); });

	// CHROME HUE and ACCENT HUE — each strip is painted in the accent AT the offset each x would choose
	// (with the other strip's offset as it stands), so it is a picture of the choice before it is made.
	const double chrome = chromeHueOffset();
	const double accent = accentHueOffset();
	drawHueStrip(canvas, "CHROME HUE", hueStripBounds(), hueResetBounds(), chrome,
	             [this, accent](double x) { return rotateHue(kChromeBase.accent, hueAt(static_cast<float>(x)) + accent); });
	drawHueStrip(canvas, "ACCENT HUE", accentStripBounds(), accentResetBounds(), accent,
	             [this, chrome](double x) { return rotateHue(kChromeBase.accent, chrome + accentAt(static_cast<float>(x))); });

	// WHAT EACH STRIP TURNS, as swatches in the colours in force: the greys and the eight window hues turn
	// with Chrome Hue alone; the three roles turn with Chrome Hue AND Accent Hue. The editor behind the scrim
	// shows it in place; this shows it all in one row.
	const visage::Font& small = font(kKnobLabelSize);
	const float swatchTop = accentStripBounds().bottom() + 20.0f;
	captionAt("WHAT EACH TURNS", swatchTop);
	const float y = swatchTop + kCaptionHeight;
	const float labelY = y + kSwatch + 3.0f;
	const auto row = [&](float x, std::span<const uint32_t> colours) {
		for (uint32_t colour : colours) {
			canvas.setColor(colour);
			canvas.fill(x, y, kSwatch, kSwatch);
			x += kSwatch + 2.0f;
		}
		return x;
	};
	const std::array<uint32_t, 7> greys { kVoid, kSurface, kSurfaceRaised, kLine, kDisabled, kMuted, kInk };
	const std::array<uint32_t, 3> roles { kAccent, kValue, kModulation };
	float x = column.x();
	const float chromeStart = x;
	x = row(x, greys);
	x = row(x + 4.0f, kInstanceTints);
	const float chromeEnd = x;
	x += 10.0f;
	const float rolesStart = x;
	x = row(x, roles);
	canvas.setColor(kMuted);
	canvas.text("CHROME", small, visage::Font::kLeft, chromeStart, labelY, chromeEnd - chromeStart, 12.0f);
	canvas.text("CHROME + ACCENT", small, visage::Font::kLeft, rolesStart, labelY, column.right() - rolesStart, 12.0f);
	canvas.setColor(kDisabled);
	canvas.text("Sound colours, meters, the stereo ring and the terrain keep theirs.", small, visage::Font::kLeft,
	            column.x(), labelY + 14.0f, column.width(), 12.0f);
}

void SettingsScreen::drawHueStrip(visage::Canvas& canvas, const char* captionText, visage::Bounds strip,
                                  visage::Bounds reset, double offset, const std::function<uint32_t(double)>& colourAt) {
	canvas.setColor(kMuted);
	drawTracked(canvas, captionText, font(kBylineSize), kBylineTracking, strip.x(), strip.y() - kCaptionHeight,
	            kCaptionHeight);
	canvas.setColor(kInk);
	canvas.text(signedDegrees(offset), font(kReadoutSize), visage::Font::kRight, strip.x(),
	            strip.y() - kCaptionHeight, strip.width(), kCaptionHeight);
	const int steps = std::max(1, static_cast<int>(strip.width() / 3.0f));
	const float step = strip.width() / static_cast<float>(steps);
	for (int i = 0; i < steps; ++i) {
		const float x = strip.x() + step * static_cast<float>(i);
		canvas.setColor(colourAt(x + step * 0.5f));
		canvas.fill(x, strip.y(), step + 0.5f, strip.height());
	}
	// THE THUMB: a bone bar with a void edge, so it reads on every hue the strip holds. Both strips share
	// one range and one mapping, so the offset's x is the same arithmetic for either.
	const double t = (std::clamp(offset, kChromeHueMin, kChromeHueMax) - kChromeHueMin) / (kChromeHueMax - kChromeHueMin);
	const float thumb = strip.x() + static_cast<float>(t) * strip.width();
	canvas.setColor(kVoid);
	canvas.fill(thumb - 2.5f, strip.y() - 3.0f, 5.0f, strip.height() + 6.0f);
	canvas.setColor(kInk);
	canvas.fill(thumb - 1.0f, strip.y() - 2.0f, 2.0f, strip.height() + 4.0f);
	// The ends and the middle, named.
	canvas.setColor(kDisabled);
	const visage::Font& small = font(kKnobLabelSize);
	const float below = strip.bottom() + 2.0f;
	canvas.text("-180\xc2\xb0", small, visage::Font::kLeft, strip.x(), below, 40.0f, 12.0f);
	canvas.text("0", small, visage::Font::kCenter, strip.x() + strip.width() * 0.5f - 20.0f, below, 40.0f, 12.0f);
	canvas.text("+180\xc2\xb0", small, visage::Font::kRight, strip.right() - 40.0f, below, 40.0f, 12.0f);
	// RESET, a flat button in the segments' idiom.
	canvas.setColor(kLine);
	canvas.fill(reset.x(), reset.y(), reset.width(), reset.height());
	canvas.setColor(offset == 0.0 ? kSurface : kSurfaceRaised);
	canvas.fill(reset.x() + 1.0f, reset.y() + 1.0f, reset.width() - 2.0f, reset.height() - 2.0f);
	canvas.setColor(offset == 0.0 ? kDisabled : kInk);
	canvas.text("RESET", font(kKnobLabelSize), visage::Font::kCenter, reset.x(), reset.y(), reset.width(),
	            reset.height());
}

void SettingsScreen::drawAbout(visage::Canvas& canvas, visage::Bounds column) {
	const visage::Font& caption = font(kBylineSize);
	canvas.setColor(kMuted);
	drawTracked(canvas, "ABOUT", caption, kBylineTracking, column.x(), column.y(), kCaptionHeight);
	const visage::Font& body = font(kReadoutSize);
	float y = column.y() + kCaptionHeight + 2.0f;
	canvas.setColor(kInk);
	canvas.text(versionLine(), body, visage::Font::kLeft, column.x(), y, column.width(), 15.0f);
	y += 15.0f;
	canvas.setColor(kMuted);
	canvas.text(buildLine(), body, visage::Font::kLeft, column.x(), y, column.width(), 15.0f);
	y += 15.0f;
	canvas.text("Owlet Records", body, visage::Font::kLeft, column.x(), y, column.width(), 15.0f);
	y += 15.0f;
	// THE PLUG: accent, underlined and lit on hover; a click opens the one fixed URL (mouseDown).
	const visage::Bounds link = plugLinkBounds();
	canvas.setColor(linkHovered_ ? kInk : kAccent);
	canvas.text(kPlugText, body, visage::Font::kLeft, link.x(), link.y(), link.width() + 4.0f, link.height());
	if (linkHovered_) {
		canvas.fill(link.x(), link.bottom() - 1.0f, link.width(), 1.0f);
	}
	y += 15.0f + kRowGap;
	// THE WAY TO THE THIRD-PARTY PLUGIN PAGE: one button (the switch, the folders and the blocklist are on it).
	{
		const visage::Bounds locations = pluginLocationsButtonBounds();
		const std::array<std::string, 1> manage { "THIRD-PARTY PLUGINS..." };
		drawSegments(canvas, manage, -1, [&locations](size_t) { return locations; });
		y = locations.bottom() + kRowGap;
	}

#ifdef FEATHERS_DEBUG_OPTIONS
	// DEBUG OPTIONS (its own section, so a release can drop the whole of it in one place —
	// `FEATHERS_DEBUG_OPTIONS`). REPAINT, Partial | Every frame: the canvas's full-redraw switch (`full_redraw.h`),
	// with what it costs written under it, since this screen has no tooltips. Then, in a diagnostic build, the
	// editor's frame times and session counters (`frame_timing.h`).
	{
		y = debugOptionsTop();
		canvas.setColor(kMuted);
		drawTracked(canvas, "DEBUG OPTIONS", caption, kBylineTracking, column.x(), y, kCaptionHeight);
		const visage::Bounds partial = repaintSegmentBounds(0);
		canvas.setColor(kMuted);
		drawTracked(canvas, "REPAINT", caption, kBylineTracking, column.x(), partial.y() - kCaptionHeight,
		            kCaptionHeight);
		const std::array<std::string, 2> repaint { "PARTIAL", "EVERY FRAME" };
		drawSegments(canvas, repaint, fullRedraw() ? 1 : 0,
		             [this](size_t i) { return repaintSegmentBounds(static_cast<int>(i)); });
		const visage::Font& hintFace = font(kKnobLabelSize);
		y = partial.bottom() + 3.0f;
		canvas.setColor(kDisabled);
		for (const std::string& line : wrappedLines(kRepaintHint, hintFace, column.width())) {
			canvas.text(line, hintFace, visage::Font::kLeft, column.x(), y, column.width(), 11.0f);
			y += 11.0f;
		}
		y += 6.0f;
		if (const std::string frames = frameTimingLine(); !frames.empty()) {
			if (!frameTimingTimer_.isRunning()) {
				frameTimingTimer_.startTimer(500);
			}
			canvas.setColor(kMuted);
			drawTracked(canvas, "FRAME TIMES", caption, kBylineTracking, column.x(), y, kCaptionHeight);
			y += kCaptionHeight + 2.0f;
			const visage::Font& small = font(kKnobLabelSize + 1.0f);
			canvas.setColor(kInk);
			for (const std::string& line : wrappedLines(frames, small, column.width())) {
				canvas.text(line, small, visage::Font::kLeft, column.x(), y, column.width(), 11.0f);
				y += 11.0f;
			}
		}
		y += kRowGap;
	}
#endif

	canvas.setColor(kMuted);
	drawTracked(canvas, "CREDITS", caption, kBylineTracking, column.x(), y, kCaptionHeight);
	y += kCaptionHeight + 2.0f;
	// FROM THIRD-PARTY-NOTICES.md AT BUILD TIME (cmake/GenerateCredits.cmake), so this cannot drift from
	// what ships. Clipped at the panel's foot rather than shrunk: the notices file is the full text.
	const visage::Font& small = font(kKnobLabelSize + 1.0f);
	constexpr float kCreditLine = 11.0f;
	canvas.setColor(kDisabled);
	for (const char* credit : credits::kRequired) {
		for (const std::string& line : wrappedLines(credit, small, column.width())) {
			if (y + kCreditLine > column.bottom()) {
				return;
			}
			canvas.text(line, small, visage::Font::kLeft, column.x(), y, column.width(), kCreditLine);
			y += kCreditLine;
		}
		y += 3.0f;
	}
	if (y + kCreditLine <= column.bottom()) {
		canvas.text("Full licences: THIRD-PARTY-NOTICES.md", small, visage::Font::kLeft, column.x(), y,
		            column.width(), kCreditLine);
	}
}

//------------------------------------------------------------------------------------------------//
// PLUGIN LOCATIONS                                                                                 //
//------------------------------------------------------------------------------------------------//

namespace {
constexpr float kLocationRowHeight = 24.0f;
constexpr float kHostBlock = 80.0f; ///< the host switch under the intro: its caption, the segments and the hint
constexpr float kLocationsIntro = 40.0f + kHostBlock;
constexpr float kLocationsFoot = 40.0f;
constexpr float kLocationButtonWidth = 110.0f;
constexpr float kBlockedRowHeight = 36.0f;
constexpr float kBlockedMoreHeight = 14.0f;
constexpr float kBlockedShare = 0.6f; ///< the most of the page's list the blocklisted files take; the folders have the rest
constexpr float kRetryWidth = 60.0f;
constexpr int kScanPollMs = 150;

std::string counted(size_t n, const char* one) { return std::to_string(n) + " " + one + (n == 1 ? "" : "s"); }
} // namespace

std::vector<SettingsScreen::BlockedRow> SettingsScreen::blockedRows() {
	std::vector<BlockedRow> rows;
	for (const hosting::BlockedFile& b : hosting::pluginDirectory().blocked()) {
		const std::filesystem::path path(b.path);
		rows.push_back({ b.path, path.filename().string() + "  in " + path.parent_path().string(), b.reason });
	}
	return rows;
}

std::string SettingsScreen::locationStatusLine() {
	const hosting::PluginDirectory& directory = hosting::pluginDirectory();
	if (const std::string running = directory.statusLine(); !running.empty()) {
		return running;
	}
	if (!directory.scanFinished()) {
		return kLocationsIntroText;
	}
	size_t files = 0;
	for (const hosting::PluginDirectory::FolderInfo& folder : directory.folders()) {
		files += folder.files;
	}
	const size_t blocked = directory.blocked().size();
	const std::string road = directory.scanRoad(); // WHICH ROAD THE FILES WERE READ BY, said when it is the product's (a helper process) or a fallback with its reason
	return "Scan finished: " + counted(directory.everything().size(), "plugin") + " in " + counted(files, "file") + (blocked > 0 ? "; " + counted(blocked, "file") + " blocked" : std::string()) + "."
	       + (road.empty() ? std::string() : " Files read by " + road + ".");
}

std::string SettingsScreen::locationsSignature() {
	std::string s = locationStatusLine();
	for (const LocationRow& row : locationRows()) {
		s += '\n' + row.path.string() + '\t' + row.status;
	}
	for (const BlockedRow& row : blockedRows()) {
		s += '\n' + row.path;
	}
	return s;
}

bool SettingsScreen::pollScanStatus() {
	std::string now = locationsSignature();
	if (now == drawnLocations_) {
		return false;
	}
	drawnLocations_ = std::move(now);
	redraw();
	return true;
}

bool SettingsScreen::retryBlocked(size_t row) {
	const std::vector<BlockedRow> rows = blockedRows();
	if (row >= rows.size() || !hosting::pluginDirectory().retry(rows[row].path)) {
		return false;
	}
	redraw();
	return true;
}

void SettingsScreen::clearBlocked() {
	hosting::pluginDirectory().clearBlocked();
	redraw();
}

size_t SettingsScreen::blockedRowCapacity() const {
	const float list = locationsContent().height() - kLocationsIntro - kLocationsFoot;
	return static_cast<size_t>(std::max(1.0f, list * kBlockedShare / kBlockedRowHeight));
}

float SettingsScreen::blockedHeight() const {
	const size_t blocked = hosting::pluginDirectory().blocked().size();
	const size_t shown = std::min(blocked, blockedRowCapacity());
	return static_cast<float>(shown) * kBlockedRowHeight + (shown < blocked ? kBlockedMoreHeight : 0.0f);
}

visage::Bounds SettingsScreen::locationBlockedBounds(size_t row) const {
	const visage::Bounds c = locationsContent();
	return { c.x(), c.y() + kLocationsIntro + kBlockedRowHeight * static_cast<float>(row), c.width(), kBlockedRowHeight };
}

visage::Bounds SettingsScreen::locationRetryBounds(size_t row) const {
	const visage::Bounds r = locationBlockedBounds(row);
	return { r.right() - kRetryWidth, r.y() + (kBlockedRowHeight - kRowHeight) * 0.5f, kRetryWidth, kRowHeight };
}

std::vector<SettingsScreen::LocationRow> SettingsScreen::locationRows() {
	std::vector<LocationRow> rows;
	for (const hosting::PluginDirectory::FolderInfo& f : hosting::pluginDirectory().folders()) {
		LocationRow row;
		row.path = f.path;
		row.user = f.user;
		row.tag = f.user ? "YOURS" : "STANDARD";
		if (!f.exists) {
			row.status = "missing";
		}
		else if (!f.readable) {
			row.status = "cannot be read";
		}
		else if (f.plugins == 0) {
			row.status = "none found";
		}
		else {
			row.status = std::to_string(f.plugins) + (f.plugins == 1 ? " plugin" : " plugins");
		}
		rows.push_back(std::move(row));
	}
	return rows;
}

void SettingsScreen::showLocations(bool on) {
	page_ = on ? Page::Locations : Page::Main;
	redraw();
}

bool SettingsScreen::addPluginFolder(const std::filesystem::path& folder) {
	if (folder.empty()) {
		return false;
	}
	hosting::PluginDirectory& directory = hosting::pluginDirectory();
	std::vector<std::filesystem::path> folders = directory.userFolders();
	for (const hosting::PluginDirectory::FolderInfo& f : directory.folders()) {
		if (f.path == folder) {
			return false; // already looked in, standard or the user's
		}
	}
	folders.push_back(folder);
	directory.setUserFolders(folders);
	if (onPluginFoldersChanged) {
		onPluginFoldersChanged(directory.userFolders());
	}
	directory.rescan();
	redraw();
	return true;
}

bool SettingsScreen::removePluginFolder(size_t row) {
	const std::vector<LocationRow> rows = locationRows();
	if (row >= rows.size() || !rows[row].user) {
		return false;
	}
	hosting::PluginDirectory& directory = hosting::pluginDirectory();
	std::vector<std::filesystem::path> folders = directory.userFolders();
	std::erase(folders, rows[row].path);
	directory.setUserFolders(folders);
	if (onPluginFoldersChanged) {
		onPluginFoldersChanged(directory.userFolders());
	}
	directory.rescan();
	redraw();
	return true;
}

void SettingsScreen::beginAddFolder() {
	FileDialogOptions options;
	options.mode = FileDialogOptions::Mode::OpenFolder;
	options.title = "Add a plugin folder";
	options.parent = nativeWindowOf(this);
	(void)fileDialog_.open(options, [this](const FileDialogResult& result) {
		if (result.chosen()) {
			(void)addPluginFolder(result.path);
		}
	});
}

visage::Bounds SettingsScreen::locationsContent() const {
	const visage::Bounds panel = panelBounds();
	return { panel.x() + kPad, panel.y() + kHeadHeight + kPad, panel.width() - 2.0f * kPad, panel.height() - kHeadHeight - 2.0f * kPad };
}

size_t SettingsScreen::locationRowCapacity() const {
	const visage::Bounds c = locationsContent();
	return static_cast<size_t>(std::max(0.0f, (c.height() - kLocationsIntro - kLocationsFoot - blockedHeight()) / kLocationRowHeight));
}

visage::Bounds SettingsScreen::locationRowBounds(size_t row) const {
	const visage::Bounds c = locationsContent();
	return { c.x(), c.y() + kLocationsIntro + blockedHeight() + kLocationRowHeight * static_cast<float>(row), c.width(), kLocationRowHeight };
}

visage::Bounds SettingsScreen::locationRemoveBounds(size_t row) const {
	const visage::Bounds r = locationRowBounds(row);
	return { r.right() - kLocationRowHeight, r.y(), kLocationRowHeight, r.height() };
}

visage::Bounds SettingsScreen::locationAddBounds() const {
	const visage::Bounds c = locationsContent();
	return { c.x(), c.bottom() - kRowHeight - 6.0f, kLocationButtonWidth, kRowHeight };
}

visage::Bounds SettingsScreen::locationRescanBounds() const {
	const visage::Bounds add = locationAddBounds();
	return { add.right() + 10.0f, add.y(), kLocationButtonWidth, kRowHeight };
}

visage::Bounds SettingsScreen::locationClearBounds() const {
	const visage::Bounds rescan = locationRescanBounds();
	return { rescan.right() + 10.0f, rescan.y(), kLocationButtonWidth, kRowHeight };
}

visage::Bounds SettingsScreen::locationBackBounds() const {
	const visage::Bounds c = locationsContent();
	return { c.right() - kLocationButtonWidth, c.bottom() - kRowHeight - 6.0f, kLocationButtonWidth, kRowHeight };
}

void SettingsScreen::drawLocations(visage::Canvas& canvas) {
	const visage::Bounds c = locationsContent();
	const visage::Font& caption = font(kBylineSize);
	canvas.setColor(kMuted);
	drawTracked(canvas, "PLUGIN LOCATIONS", caption, kBylineTracking, c.x(), c.y(), kCaptionHeight);
	const visage::Font& small = font(kKnobLabelSize + 1.0f);
	// THE PAGE'S STATUS LINE: what the page is for until a scan runs, then where the scan stands and what it left.
	drawnLocations_ = locationsSignature();
	const bool scanning = hosting::pluginDirectory().scanProgress().running;
	if (scanning && !scanTimer_.isRunning()) {
		scanTimer_.startTimer(kScanPollMs);
	}
	canvas.setColor(scanning || hosting::pluginDirectory().scanFinished() ? kInk : kDisabled);
	canvas.text(locationStatusLine(), small, visage::Font::kLeft, c.x(), c.y() + kCaptionHeight + 4.0f, c.width(), 12.0f);
	// HOST THIRD-PARTY PLUGINS - On | Off, and what the choice costs: the switch lives on this page, beside the folders it governs.
	{
		const visage::Bounds on = hostPluginsSegmentBounds(0);
		canvas.setColor(kMuted);
		drawTracked(canvas, "HOST THIRD-PARTY PLUGINS", caption, kBylineTracking, c.x(), on.y() - kCaptionHeight, kCaptionHeight);
		const std::array<std::string, 2> hostChoices { "ON", "OFF" };
		drawSegments(canvas, hostChoices, hosting::hostingEnabled() ? 0 : 1, [this](size_t i) { return hostPluginsSegmentBounds(static_cast<int>(i)); });
		float hy = on.bottom() + 3.0f;
		canvas.setColor(kDisabled);
		for (const std::string& line : wrappedLines(kHostPluginsHint, font(kKnobLabelSize), c.width())) {
			canvas.text(line, font(kKnobLabelSize), visage::Font::kLeft, c.x(), hy, c.width(), 11.0f);
			hy += 11.0f;
		}
	}
	if (const visage::Bounds on = newWindowsSegmentBounds(0); on.width() > 0.0f) {
		canvas.setColor(kMuted);
		drawTracked(canvas, "NEW PLUGIN WINDOWS (EXPERIMENTAL)", caption, kBylineTracking, on.x(), on.y() - kCaptionHeight, kCaptionHeight);
		const std::array<std::string, 2> choices { "ON", "OFF" };
		drawSegments(canvas, choices, window_kind::switchedOn() ? 0 : 1, [this](size_t i) { return newWindowsSegmentBounds(static_cast<int>(i)); });
	}
	const std::vector<LocationRow> rows = locationRows();
	const size_t shown = std::min(rows.size(), locationRowCapacity());
	const visage::Font& face = font(kControlSize);
	for (size_t i = 0; i < shown; ++i) {
		const visage::Bounds r = locationRowBounds(i);
		canvas.setColor(kLine);
		canvas.fill(r.x(), r.bottom() - 1.0f, r.width(), 1.0f);
		const bool bad = rows[i].status == "missing" || rows[i].status == "cannot be read";
		const float tagW = 70.0f;
		const float statusW = 96.0f;
		const float removeW = rows[i].user ? kLocationRowHeight : 0.0f;
		canvas.setColor(kInk);
		canvas.text(hosting::utf8Of(rows[i].path), face, visage::Font::kLeft, r.x(), r.y(), r.width() - tagW - statusW - removeW - 8.0f, r.height());
		canvas.setColor(kMuted);
		canvas.text(rows[i].tag, small, visage::Font::kLeft, r.right() - removeW - statusW - tagW, r.y(), tagW, r.height());
		canvas.setColor(bad ? kAccent : kMuted);
		canvas.text(rows[i].status, small, visage::Font::kRight, r.right() - removeW - statusW, r.y(), statusW, r.height());
		if (rows[i].user) {
			const visage::Bounds x = locationRemoveBounds(i);
			canvas.setColor(kMuted);
			canvas.text("\xc3\x97", font(16.0f), visage::Font::kCenter, x.x(), x.y(), x.width(), x.height());
		}
	}
	if (shown < rows.size()) {
		canvas.setColor(kDisabled);
		canvas.text("... and " + std::to_string(rows.size() - shown) + " more", small, visage::Font::kLeft, c.x(), locationRowBounds(shown).y(), c.width(), 14.0f);
	}
	const auto button = [&](visage::Bounds b, const char* label) {
		canvas.setColor(kLine);
		canvas.fill(b.x(), b.y(), b.width(), b.height());
		canvas.setColor(kSurfaceRaised);
		canvas.fill(b.x() + 1.0f, b.y() + 1.0f, b.width() - 2.0f, b.height() - 2.0f);
		canvas.setColor(kInk);
		canvas.text(label, face, visage::Font::kCenter, b.x(), b.y(), b.width(), b.height());
	};
	// THE BLOCKLISTED FILES, above the folders: which, why, and a way to try each again.
	const std::vector<BlockedRow> blocked = blockedRows();
	const size_t blockedShown = std::min(blocked.size(), blockedRowCapacity());
	for (size_t i = 0; i < blockedShown; ++i) {
		const visage::Bounds r = locationBlockedBounds(i);
		const float textW = r.width() - kRetryWidth - 8.0f;
		canvas.setColor(kLine);
		canvas.fill(r.x(), r.bottom() - 1.0f, r.width(), 1.0f);
		canvas.setColor(kInk);
		canvas.text(blocked[i].title, face, visage::Font::kLeft, r.x(), r.y() + 3.0f, textW, 15.0f);
		canvas.setColor(kAccent);
		canvas.text("Blocked: " + blocked[i].reason, small, visage::Font::kLeft, r.x(), r.y() + 19.0f, textW, 13.0f);
		button(locationRetryBounds(i), "RETRY");
	}
	if (blockedShown < blocked.size()) {
		canvas.setColor(kDisabled);
		canvas.text("... and " + std::to_string(blocked.size() - blockedShown) + " more blocked", small, visage::Font::kLeft, c.x(), locationBlockedBounds(blockedShown).y(), c.width(), kBlockedMoreHeight);
	}
	button(locationAddBounds(), FileDialog::available() ? "ADD FOLDER..." : "NO CHOOSER");
	button(locationRescanBounds(), "RESCAN");
	if (!blocked.empty()) {
		button(locationClearBounds(), "CLEAR ALL");
	}
	button(locationBackBounds(), "BACK");
}

void SettingsScreen::draw(visage::Canvas& canvas) {
	// THE SCRIM: the editor stays visible behind, dimmed, so a hue being dragged is seen in place.
	canvas.setColor(withAlpha(kVoid, 0.55f));
	canvas.fill(0.0f, 0.0f, width(), height());

	const visage::Bounds panel = panelBounds();
	if (panel.width() <= 0.0f || panel.height() <= 0.0f) {
		return;
	}
	canvas.setColor(kLine);
	canvas.roundedRectangle(panel.x(), panel.y(), panel.width(), panel.height(), kCardCorner);
	canvas.setColor(kSurface);
	canvas.roundedRectangle(panel.x() + 1.0f, panel.y() + 1.0f, panel.width() - 2.0f, panel.height() - 2.0f,
	                        kCardCorner - 1.0f);

	// THE HEAD: the wordmark as the header sets it, "SETTINGS" after it, the × at the right.
	const visage::Font& wordmark = font(kWordmarkSize);
	// (the × owns the left end when the desk puts window controls there, and the wordmark follows it)
	float pen = panel.x() + kPad + (windowControlsSide() == WindowControlsSide::Left ? kHeadHeight - kPad * 0.5f : 0.0f);
	const float wordTop = panel.y() + (kHeadHeight - kWordmarkSize * 1.4f) * 0.5f;
	// One colour, as in the header: every letter is ink.
	canvas.setColor(kInk);
	drawTracked(canvas, "FEATHERS", wordmark, kWordmarkTracking, pen, wordTop, kWordmarkSize * 1.4f);
	pen += trackedWidth(wordmark, "FEATHERS", kWordmarkTracking) +
	       kWordmarkTracking * static_cast<float>(wordmark.size());
	canvas.setColor(kMuted);
	drawTracked(canvas, "SETTINGS", font(kBylineSize), kBylineTracking, pen + 10.0f, panel.y(), kHeadHeight);
	const visage::Bounds close = closeBounds();
	canvas.setColor(kMuted);
	canvas.text("\xc3\x97", font(16.0f), visage::Font::kCenter, close.x(), close.y(), close.width(),
	            close.height());
	canvas.setColor(kLine);
	canvas.fill(panel.x() + 1.0f, panel.y() + kHeadHeight, panel.width() - 2.0f, 1.0f);
	if (page_ == Page::Locations) {
		drawLocations(canvas);
		return;
	}
	// The rule between the two parts.
	const float split = panel.x() + panel.width() * kSettingsShare;
	canvas.fill(split, panel.y() + kHeadHeight + kPad, 1.0f, panel.height() - kHeadHeight - 2.0f * kPad);

	drawSettings(canvas, settingsColumn());
	drawAbout(canvas, aboutColumn());
}

} // namespace feathers::ui
