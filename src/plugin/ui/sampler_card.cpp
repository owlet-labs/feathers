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

#include "plugin/ui/sampler_card.h"

#include "device/utf8_path.h"
#include "fx/sampler/sample_file.h"
#include "plugin/ui/card_wheel_gate.h"
#include "plugin/ui/document_portal.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/theme.h"

#include <algorithm>
#include <cmath>

namespace feathers::ui {

namespace smp = fx::sampler;

//--------------------------------------------------------------------------------------------------//
// THE PICTURE                                                                                       //
//--------------------------------------------------------------------------------------------------//

SampleStrip::SampleStrip(Roads roads, DeviceControl& start, DeviceControl& end, DeviceControl& loopStart, DeviceControl& loopEnd,
                         DeviceControl& loop)
    : roads_(std::move(roads)), start_(&start), end_(&end), loopStart_(&loopStart), loopEnd_(&loopEnd), loop_(&loop) {
	for (int m = 0; m < kMarkerCount; ++m) {
		DeviceControl* control = m < 4 ? &marker(m) : m == 4 ? roads_.fadeIn : m == 5 ? roads_.fadeOut : m == 6 ? roads_.crossfade : roads_.offset;
		if (control != nullptr) {
			mods_[static_cast<size_t>(m)] = ModHandle({ ModHandleAxis { control, true, [this, m](double v) { return xOf(fractionOfValue(m, v)); } } });
		}
	}
	onMouseDown() = [this](const visage::MouseEvent& e) { down(e); };
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (panning_) {
			const double span = viewHi_ - viewLo_;
			const float w = std::max(1.0f, static_cast<float>(width()) - 2.0f * kInset);
			const double lo = panAnchorLo_ - static_cast<double>(e.position.x - panAnchorX_) / static_cast<double>(w) * span;
			setView(lo, lo + span);
			return;
		}
		if (routing_ >= 0) {
			mods_[static_cast<size_t>(routing_)].dragRoute(e);
			redraw();
			return;
		}
		move(e.position.x);
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (panning_) {
			panning_ = false;
			return;
		}
		if (routing_ >= 0) {
			(void)mods_[static_cast<size_t>(routing_)].endRoute();
			routing_ = -1;
			redraw();
			return;
		}
		release();
	};
	onMouseMove() = [this](const visage::MouseEvent& e) {
		const int now = grabAt(e.position);
		if (now != hover_) {
			hover_ = now;
			redraw();
		}
	};
	onMouseExit() = [this](const visage::MouseEvent&) {
		if (hover_ != -1) {
			hover_ = -1;
			redraw();
		}
	};
	// THE WHEEL IS THE LANE'S UNLESS THE CARD IS FOCUSED (`card_wheel_gate.h`): a plot passing under the pointer must not take a scroll across the lane.
	onMouseWheel() = [this](const visage::MouseEvent& e) {
		if (!roads_.zoomable || !cardTakesWheel(*this, e)) {
			return false;
		}
		if (e.wheel_delta_x == 0.0f && e.wheel_delta_y == 0.0f) {
			return false;
		}
		wheel(e.position.x, e.wheel_delta_x, e.wheel_delta_y);
		return true;
	};
}

bool SampleStrip::markerShown(int m) const {
	if (m >= 4) {
		DeviceControl* c = m == 4 ? roads_.fadeIn : m == 5 ? roads_.fadeOut : m == 6 ? roads_.crossfade : roads_.offset;
		if (c == nullptr || !roads_.seconds || roads_.seconds() <= 0.0) { // a file is there when it has a length
			return false;
		}
		if (m == 6) {
			return loopShown() && static_cast<int>(std::lround(loop_->value())) == 1; // the seam is a Forward loop's
		}
		return m != 7 || static_cast<bool>(roads_.shiftOf); // the Offset bar needs the shift it draws
	}
	if (m >= 2) {
		return loopShown();
	}
	if (!roads_.pointsNeedFile) {
		return true;
	}
	if (roads_.seconds) {
		return roads_.seconds() > 0.0; // no file: Start and End are not there
	}
	return roads_.peaks && !roads_.peaks().empty();
}

double SampleStrip::shift() const {
	return roads_.offset != nullptr && roads_.shiftOf ? roads_.shiftOf(start_->value(), end_->value(), roads_.offset->value()) : 0.0;
}

float SampleStrip::plotTop() const { return roads_.labelOverWave ? kInset : kLabelHeight + 2.0f; }
float SampleStrip::plotWave() const { return std::max(1.0f, static_cast<float>(height()) - plotTop() - kInset); }

double SampleStrip::fractionOfValue(int m, double v) const {
	const double d = shift(); // THE OFFSET'S SHIFT: every place on the plot is the base value's, moved by it
	const double lo = std::clamp(std::min(start_->value(), end_->value()), 0.0, 1.0) + d;
	const double hi = std::clamp(std::max(start_->value(), end_->value()), 0.0, 1.0) + d;
	const double seconds = roads_.seconds ? std::max(roads_.seconds(), 1.0e-9) : 1.0;
	if (m == 4) {
		return std::min(lo + std::exp2(v) / seconds, hi); // Fade In: from Start by its time
	}
	if (m == 5) {
		return std::max(hi - std::exp2(v) / seconds, lo); // Fade Out: back from End by its time
	}
	if (m == 6) {
		const double l0 = std::min(markerFraction(2), markerFraction(3));
		const double l1 = std::max(markerFraction(2), markerFraction(3));
		return l1 - std::clamp(v, 0.0, 0.5) * (l1 - l0); // the seam window's start
	}
	if (m == 7) {
		// THE OFFSET BAR'S LEFT EDGE at this Offset: the base Start moved by the shift this value would make.
		return std::clamp(start_->value(), 0.0, 1.0) + (roads_.shiftOf ? roads_.shiftOf(start_->value(), end_->value(), v) : 0.0);
	}
	if (m < 2 || !roads_.loopOfRegion) {
		return std::clamp(v + d, 0.0, 1.0);
	}
	const double s = std::clamp(start_->value(), 0.0, 1.0);
	const double e = end_->value() > s ? std::min(end_->value(), 1.0) : 1.0; // an End at or before Start: the file's end
	return s + d + std::clamp(v, 0.0, 1.0) * (e - s);
}

visage::Point SampleStrip::markerCentre(int m) const {
	const float top = plotTop();
	const float wave = plotWave();
	if (m < 4) {
		return { xOf(markerFraction(m)), top - 1.5f };
	}
	if (m == 7) {
		return { xOf(0.5 * (markerFraction(0) + markerFraction(1))), static_cast<float>(height()) - 3.0f - 0.5f * kBarHeight }; // the bar's middle
	}
	return { xOf(markerFraction(m)), top + (m == 6 ? 0.68f : 0.3f) * wave };
}

void SampleStrip::setView(double lo, double hi) {
	const double span = std::clamp(hi - lo, kMinView, 1.0);
	const double from = std::clamp(lo, 0.0, 1.0 - span);
	if (from != viewLo_ || from + span != viewHi_) {
		viewLo_ = from;
		viewHi_ = from + span;
		redraw();
	}
}

void SampleStrip::zoomAbout(double fraction, double factor) {
	const double span = viewHi_ - viewLo_;
	const double next = std::clamp(span * factor, kMinView, 1.0);
	const double at = span > 0.0 ? (fraction - viewLo_) / span : 0.5; // where the fraction stands in the view: it stays there
	setView(fraction - at * next, fraction - at * next + next);
}

void SampleStrip::panBy(double fractionDelta) { setView(viewLo_ + fractionDelta, viewHi_ + fractionDelta); }

void SampleStrip::wheel(float x, float deltaX, float deltaY) {
	if (std::fabs(deltaX) > std::fabs(deltaY)) {
		panBy(static_cast<double>(deltaX) * -0.08 * (viewHi_ - viewLo_)); // a horizontal wheel (a two-finger swipe) pans a share of the view
		return;
	}
	if (deltaY != 0.0f) {
		zoomAbout(fractionOf(x), deltaY > 0.0f ? 0.8 : 1.25);
	}
}

std::string SampleStrip::readout() const {
	const int m = dragging_ >= 0 ? dragging_ : hover_;
	if (m < 0 || !markerShown(m)) {
		return {};
	}
	static constexpr const char* kNames[kMarkerCount] = { "Start", "End", "Loop Start", "Loop End", "Fade In", "Fade Out", "Crossfade", "Offset" };
	return std::string(kNames[m]) + ' ' + marker(m).text();
}

bool SampleStrip::loopShown() const { return loop_->value() >= 0.5; }

DeviceControl& SampleStrip::marker(int m) const {
	switch (m) {
	case 0: return *start_;
	case 1: return *end_;
	case 2: return *loopStart_;
	case 3: return *loopEnd_;
	case 4: return *roads_.fadeIn;
	case 5: return *roads_.fadeOut;
	case 6: return *roads_.crossfade;
	default: return *roads_.offset;
	}
}

float SampleStrip::xOf(double fraction) const {
	const float w = std::max(1.0f, static_cast<float>(width()) - 2.0f * kInset);
	const double span = std::max(viewHi_ - viewLo_, kMinView);
	return kInset + static_cast<float>((std::clamp(fraction, 0.0, 1.0) - viewLo_) / span) * w;
}

double SampleStrip::fractionOf(float x) const {
	const float w = std::max(1.0f, static_cast<float>(width()) - 2.0f * kInset);
	return std::clamp(viewLo_ + static_cast<double>((x - kInset) / w) * (viewHi_ - viewLo_), 0.0, 1.0);
}

double SampleStrip::markerFraction(int m) const { return fractionOfValue(m, marker(m).value()); }

double SampleStrip::valueAt(int m, double f) const {
	const double d = shift(); // a place on the plot is the base value's, moved by the Offset's shift: the base is the place less the shift
	if (m >= 4) {
		const double lo = std::clamp(std::min(start_->value(), end_->value()), 0.0, 1.0) + d;
		const double hi = std::clamp(std::max(start_->value(), end_->value()), 0.0, 1.0) + d;
		const double seconds = roads_.seconds ? std::max(roads_.seconds(), 1.0e-9) : 1.0;
		const device::ParamDesc& desc = marker(m).desc();
		if (m == 6) {
			const double l0 = std::min(markerFraction(2), markerFraction(3));
			const double l1 = std::max(markerFraction(2), markerFraction(3));
			return l1 > l0 ? std::clamp((l1 - f) / (l1 - l0), 0.0, 0.5) : 0.0;
		}
		const double time = (m == 4 ? f - lo : hi - f) * seconds; // the fade's length in seconds: a LogSeconds control holds its log2
		return time <= std::exp2(desc.min) ? desc.min : std::clamp(std::log2(time), desc.min, desc.max);
	}
	const double base = std::clamp(f - d, 0.0, 1.0);
	if (roads_.endAfterStart && m == 0) {
		return std::min(base, std::max(0.0, end_->value() - kMinSpan));
	}
	if (roads_.endAfterStart && m == 1) {
		return std::max(base, std::min(start_->value() + kMinSpan, 1.0));
	}
	if (m < 2 || !roads_.loopOfRegion) {
		return base;
	}
	const double s = std::clamp(start_->value(), 0.0, 1.0) + d;
	const double e = (end_->value() > start_->value() ? std::min(end_->value(), 1.0) : 1.0) + d;
	return e - s > 0.0 ? std::clamp((f - s) / (e - s), 0.0, 1.0) : 0.0;
}

std::pair<double, double> SampleStrip::seamSpan() const {
	if (!roads_.seam || !loopShown()) {
		return { 0.0, 0.0 };
	}
	const double share = std::clamp(roads_.seam(), 0.0, 0.5);
	const double l0 = std::min(markerFraction(2), markerFraction(3));
	const double l1 = std::max(markerFraction(2), markerFraction(3));
	const double w = std::min(share * (l1 - l0), l0); // never more than half the loop, nor more than the file holds before the loop (the partner's room)
	return w > 0.0 ? std::pair { l1 - w, l1 } : std::pair { 0.0, 0.0 };
}

int SampleStrip::markerAt(float x) const {
	int best = -1;
	float bestDistance = kGrabPixels + 1.0e-3f; // STRICTLY NEARER WINS, so a tie goes to the lower marker: End before a Loop End on it, Start before a Loop Start
	const int count = loopShown() ? 4 : 2;
	for (int m = 0; m < count; ++m) {
		if (!markerShown(m)) {
			continue; // no file: Start and End are not there to catch
		}
		const float d = std::fabs(x - xOf(markerFraction(m)));
		if (d < bestDistance) {
			best = m;
			bestDistance = d;
		}
	}
	return best;
}

int SampleStrip::grabAt(visage::Point p) const {
	// THE OFFSET BAR: the strip along the plot's bottom edge, inside the region and clear of its flags (they are caught by x at any height, this edge included).
	if (markerShown(7) && p.y >= static_cast<float>(height()) - kBarHeight - 4.0f) {
		const float a = xOf(std::min(markerFraction(0), markerFraction(1)));
		const float b = xOf(std::max(markerFraction(0), markerFraction(1)));
		if (p.x > a + kGrabPixels && p.x < b - kGrabPixels) {
			return 7;
		}
	}
	// THE DOTS FIRST, by distance on the plot (a dot's reach is its own, short of the flags' height so a press at a flag's cap is the flag's): the nearest within `kDotGrab`.
	int best = -1;
	float bestDistance = kDotGrab;
	for (int m = 4; m < 7; ++m) {
		if (!markerShown(m)) {
			continue;
		}
		const visage::Point c = markerCentre(m);
		const float d = std::hypot(p.x - c.x, p.y - c.y);
		if (d < bestDistance) {
			best = m;
			bestDistance = d;
		}
	}
	if (best >= 0) {
		return best;
	}
	return markerAt(p.x);
}

void SampleStrip::press(float x) { press(visage::Point { x, plotTop() - 1.5f }); } // at a flag's cap, clear of the dots below it

void SampleStrip::press(visage::Point p) {
	dragging_ = grabAt(p);
	if (dragging_ < 0) {
		if (roads_.open) {
			roads_.open();
		}
		return;
	}
	marker(dragging_).beginGesture();
	if (dragging_ == 7) {
		// THE OFFSET BAR IS TAKEN, NOT SET: the hand's place on the file and the Offset it held; the move carries the Offset by how far the hand goes.
		offsetAnchorF_ = fractionOf(p.x);
		offsetAnchorValue_ = marker(7).value();
		redraw();
		return;
	}
	marker(dragging_).setValue(valueAt(dragging_, fractionOf(p.x)));
	redraw();
}

visage::Bounds SampleStrip::typeInBounds(int m) const {
	const float w = 64.0f;
	const float x = std::clamp(markerCentre(m).x - 0.5f * w, 2.0f, std::max(2.0f, static_cast<float>(width()) - w - 2.0f));
	return visage::Bounds(x, std::max(0.0f, static_cast<float>(height()) - 22.0f), w, 18.0f);
}

void SampleStrip::down(const visage::MouseEvent& e) {
	// A MIDDLE PRESS PANS (a zoomed plot's way to move without a handle).
	if (e.isMiddleButton()) {
		panning_ = true;
		panAnchorX_ = e.position.x;
		panAnchorLo_ = viewLo_;
		return;
	}
	const bool closedField = typeIn_.closeIfOpen(); // a press on the plot while its field is open is the house's click-elsewhere
	const int m = grabAt(e.position);
	const int clicks = e.repeatClickCount();
	if (m >= 0) {
		ModHandle& mod = mods_[static_cast<size_t>(m)];
		// A SECONDARY PRESS ASKS ABOUT THE MARKER'S SOURCES AND SETS NOTHING.
		if (e.shouldTriggerPopup()) {
			(void)mod.showMenu(*this);
			return;
		}
		// A TRIPLE-CLICK TYPES, a double-click resets (the house's rule, `type_in.h`): the field opens on the value the reset replaced.
		if (clicks >= 3) {
			if (!closedField) {
				(void)typeIn_.open(typeInBounds(m));
			}
			return;
		}
		if (clicks != 2) {
			typeIn_.disarm();
		}
		// ARMED, A PRESS ON A MARKER ROUTES THE ARMED SOURCE TO IT, by the amount drag a knob takes.
		const size_t axis = mod.routeAxisFor(e.isAltDown(), e.position, markerCentre(m).x, e.position.y);
		if (axis != ModHandle::npos) {
			routing_ = m;
			mod.beginRoute(axis, e);
			redraw();
			return;
		}
		if (clicks == 2) {
			typeIn_.beginReset(marker(m), false);
			(void)marker(m).resetToDefault();
			typeIn_.endReset();
			redraw();
			return;
		}
	}
	press(e.position);
}

bool SampleStrip::refresh() {
	std::array<float, kMarkerCount * 6> now {};
	for (int m = 0; m < kMarkerCount; ++m) {
		if (!markerShown(m)) {
			continue;
		}
		const ModHandlePlan plan = mods_[static_cast<size_t>(m)].plan();
		if (plan.axes.empty()) {
			continue;
		}
		const ModAxisPlan& a = plan.axes.front();
		const size_t i = static_cast<size_t>(m) * 6;
		now[i + 0] = a.halo ? a.glow : 0.0f;
		now[i + 1] = a.hasStroke ? a.strokeLo : -1.0f;
		now[i + 2] = a.hasStroke ? a.strokeHi : -1.0f;
		now[i + 3] = a.hasDot ? a.dot : -1.0f;
		now[i + 4] = a.hasDotR ? a.dotR : -1.0f;
		now[i + 5] = a.stereo ? 1.0f : 0.0f;
	}
	if (now == drawnMods_) {
		return false;
	}
	drawnMods_ = now;
	redraw();
	return true;
}

void SampleStrip::move(float x) {
	if (dragging_ < 0) {
		return;
	}
	// A HANDLE TAKEN PAST THE PLOT'S EDGE PANS A ZOOMED VIEW, so a handle can be carried further than the view shows.
	const float w = static_cast<float>(width());
	if (zoomed() && (x < kInset || x > w - kInset)) {
		const float over = x < kInset ? x - kInset : x - (w - kInset);
		panBy(static_cast<double>(over) / static_cast<double>(std::max(1.0f, w - 2.0f * kInset)) * (viewHi_ - viewLo_) * 0.25);
	}
	if (dragging_ == 7) {
		// THE REGION SLIDES BY THE HAND'S TRAVEL, kept where it still lies in the file (the shift's own limits), so a drag past the end writes the limit and not more.
		const double s = std::clamp(start_->value(), 0.0, 1.0);
		const double e = end_->value() > s ? std::min(end_->value(), 1.0) : 1.0;
		marker(7).setValue(std::clamp(offsetAnchorValue_ + (fractionOf(x) - offsetAnchorF_), -s, std::max(1.0 - e, 0.0)));
		redraw();
		return;
	}
	marker(dragging_).setValue(valueAt(dragging_, fractionOf(x)));
	redraw();
}

void SampleStrip::release() {
	if (dragging_ >= 0) {
		marker(dragging_).endGesture();
	}
	dragging_ = -1;
}

void SampleStrip::dragForTest(int m, float fromX, float toX) {
	dragging_ = -1;
	press(fromX);
	if (dragging_ != m) {
		release();
		return;
	}
	move(toX);
	release();
}

void SampleStrip::dragForTest(int m, visage::Point from, visage::Point to) {
	dragging_ = -1;
	press(from);
	if (dragging_ != m) {
		release();
		return;
	}
	move(to.x);
	release();
}

void SampleStrip::dropFiles(const std::vector<std::string>& paths) {
	if (!paths.empty() && roads_.load) {
		roads_.load(paths.front());
	}
}

const char* SampleStrip::tooltipAt(visage::Point local) const {
	const int m = grabAt(local);
	if (m >= 0) {
		return marker(m).desc().tooltip;
	}
	if (roads_.hint) {
		hint_ = roads_.hint();
		return hint_.empty() ? nullptr : hint_.c_str();
	}
	return nullptr;
}

void SampleStrip::offeredControls(std::vector<Offered>& out) const {
	for (DeviceControl* c : { start_, end_, loopStart_, loopEnd_, roads_.fadeIn, roads_.fadeOut, roads_.crossfade, roads_.offset }) {
		if (c != nullptr) {
			out.push_back({ c, Road::Gesture });
		}
	}
}

void drawSamplePeaks(visage::Canvas& canvas, const std::vector<float>& peaks, float left, float span, float mid, float wave, float x0, float x1) {
	const int columns = static_cast<int>(span);
	for (int c = 0; c < columns && !peaks.empty(); ++c) {
		const size_t from = static_cast<size_t>(c) * peaks.size() / static_cast<size_t>(columns);
		const size_t to = std::max(from + 1, static_cast<size_t>(c + 1) * peaks.size() / static_cast<size_t>(columns));
		float peak = 0.0f;
		for (size_t i = from; i < to && i < peaks.size(); ++i) {
			peak = std::max(peak, peaks[i]);
		}
		const float x = left + static_cast<float>(c) + 0.5f;
		const bool inside = x >= x0 && x <= x1;
		canvas.setColor(withAlpha(kValue, inside ? 0.6f : 0.18f));
		const float half = std::min(1.0f, peak) * 0.5f * wave;
		canvas.segment(x, mid - half, x, std::max(mid + half, mid - half + 1.0f), 1.0f, false);
	}
}

void SampleStrip::draw(visage::Canvas& canvas) {
	const auto w = static_cast<float>(width());
	const auto h = static_cast<float>(height());
	canvas.setColor(withAlpha(kVoid, 0.6f));
	canvas.roundedRectangle(0.0f, 0.0f, w, h, 3.0f);
	const float top = plotTop();
	const float wave = plotWave();
	const float mid = top + 0.5f * wave;
	const std::vector<float> peaks = roads_.peaks ? roads_.peaks() : std::vector<float> {};
	const float x0 = xOf(std::min(markerFraction(0), markerFraction(1))); // THE FLAGS STAND WHERE THE OFFSET PUTS THEM
	const float x1 = xOf(std::max(markerFraction(0), markerFraction(1)));
	const float span = std::max(1.0f, w - 2.0f * kInset);
	if (!peaks.empty()) {
		if (zoomed() && roads_.peaksIn) {
			// ZOOMED: the span's own peaks, one a pixel, kept while the view, the width and the sample stand (a repaint is not a re-read of the file).
			const int columns = static_cast<int>(span);
			const uint64_t serial = roads_.serial ? roads_.serial() : 0;
			if (viewLo_ != zoomLo_ || viewHi_ != zoomHi_ || columns != zoomColumns_ || serial != zoomSerial_) {
				zoomPeaks_ = roads_.peaksIn(viewLo_, viewHi_, columns);
				zoomLo_ = viewLo_;
				zoomHi_ = viewHi_;
				zoomColumns_ = columns;
				zoomSerial_ = serial;
			}
			drawSamplePeaks(canvas, zoomPeaks_, kInset, span, mid, wave, x0, x1);
		}
		else {
			drawSamplePeaks(canvas, peaks, kInset, span, mid, wave, x0, x1);
		}
	}
	else {
		canvas.setColor(withAlpha(kMuted, 0.9f));
		canvas.text("drop a WAV, AIFF or FLAC here, or click to open one", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, mid - 6.0f, w, 12.0f);
	}
	paintOrder_.clear();
	paintOrder_ += 'w'; // the wave
	// THE LOOP, while it is on: a band between its two markers.
	if (loopShown()) {
		const float l0 = xOf(std::min(markerFraction(2), markerFraction(3)));
		const float l1 = xOf(std::max(markerFraction(2), markerFraction(3)));
		canvas.setColor(withAlpha(kAccent, 0.15f));
		canvas.rectangle(l0, top, std::max(1.0f, l1 - l0), wave);
		canvas.setColor(withAlpha(kAccent, 0.7f));
		for (const float x : { l0, l1 }) {
			canvas.segment(x, top, x, top + wave, 1.0f, true);
		}
	}
	// THE SEAM, a Forward loop's crossfade window before its end.
	if (const auto [s0, s1] = seamSpan(); s1 > s0) {
		canvas.setColor(withAlpha(kAccent, 0.35f));
		canvas.rectangle(xOf(s0), top, std::max(1.0f, xOf(s1) - xOf(s0)), wave);
	}
	// THE FADES AS RAMPS: In rises from Start to its dot, Out falls from its dot to End (the shape the voice multiplies in: a ramp from nothing to the file), drawn under the name and the handles.
	const bool fades = markerShown(4) && markerShown(5);
	if (fades) {
		const float bottom = top + wave;
		canvas.setColor(withAlpha(kInk, 0.75f));
		canvas.segment(x0, bottom, markerCentre(4).x, markerCentre(4).y, 1.2f, true);
		canvas.segment(markerCentre(5).x, markerCentre(5).y, x1, bottom, 1.2f, true);
	}
	// THE OFFSET, while it moves the region: a faint line where Start and End stand without it (the ghost, not grabbable), and the bar along the bottom edge that IS the region.
	if (markerShown(7)) {
		const double d = shift();
		if (d != 0.0) {
			const float g0 = xOf(std::min(start_->value(), end_->value()));
			const float g1 = xOf(std::max(start_->value(), end_->value()));
			canvas.setColor(withAlpha(kAccent, 0.3f));
			for (const float x : { g0, g1 }) {
				canvas.segment(x, top, x, top + wave, 1.0f, true);
			}
		}
		const float barTop = h - 3.0f - kBarHeight;
		canvas.setColor(withAlpha(kMuted, 0.25f));
		canvas.roundedRectangle(kInset, barTop, span, kBarHeight, 2.0f);
		canvas.setColor(withAlpha(kAccent, dragging_ == 7 ? 0.8f : 0.55f));
		canvas.roundedRectangle(x0, barTop, std::max(2.0f, x1 - x0), kBarHeight, 2.0f);
	}
	// THE FILE'S NAME AND LOAD (the FM Oscillator's Sample row), painted here so the markers go over them: a handle is never under the name.
	if (roads_.paintOverlay) {
		roads_.paintOverlay(canvas);
		paintOrder_ += 'o';
	}
	// EACH MARKER'S MODULATION UNDER ITS HANDLE: the halo while a source is armed, and the stroke from the base to the modulated place (the handle stays at the base).
	for (int m = 0; m < kMarkerCount; ++m) {
		if (markerShown(m)) {
			const visage::Point c = markerCentre(m);
			mods_[static_cast<size_t>(m)].drawUnder(canvas, c.x, c.y, m < 4 ? 3.0f : kDotRadius);
		}
	}
	if (!roads_.pointsNeedFile || !peaks.empty()) {
		paintOrder_ += 'm';
		canvas.setColor(kAccent);
		for (const float x : { x0, x1 }) {
			if (x >= 0.0f && x <= w) { // a flag outside a zoomed view is not drawn
				canvas.segment(x, top, x, top + wave, 1.2f, true);
				canvas.rectangle(x - 3.0f, top - 3.0f, 6.0f, 3.0f);
			}
		}
		// THE DOTS: the fades' and the crossfade's handles, filled in the accent.
		for (int m = 4; m < kMarkerCount; ++m) {
			if (markerShown(m)) {
				const visage::Point c = markerCentre(m);
				canvas.setColor(kAccent);
				canvas.circle(c.x - kDotRadius, c.y - kDotRadius, kDotRadius * 2.0f);
			}
		}
	}
	// AND THE LIVE DOT OVER IT.
	for (int m = 0; m < kMarkerCount; ++m) {
		if (markerShown(m)) {
			const visage::Point c = markerCentre(m);
			mods_[static_cast<size_t>(m)].drawOver(canvas, c.x, c.y, m < 4 ? 3.0f : kDotRadius);
		}
	}
	canvas.setColor(withAlpha(kInk, 0.85f));
	canvas.text(roads_.label ? roads_.label() : std::string(), font(kKnobReadoutSize), visage::Font::kLeft, kInset, 1.0f, w - 2.0f * kInset,
	            kLabelHeight);
	// THE ZOOM, said where it is read (bottom left): "x4" is a quarter of the file in the plot.
	if (zoomed()) {
		const std::string tag = "x" + std::to_string(static_cast<int>(std::lround(1.0 / (viewHi_ - viewLo_))));
		const float tw = textWidth(tag, font(kKnobReadoutSize)) + 8.0f;
		canvas.setColor(withAlpha(kVoid, 0.8f));
		const float ty = h - 14.0f - (markerShown(7) ? kBarHeight + 3.0f : 0.0f); // above the Offset bar when there is one
		canvas.roundedRectangle(2.0f, ty, tw, 12.0f, 3.0f);
		canvas.setColor(kAccent);
		canvas.text(tag, font(kKnobReadoutSize), visage::Font::kCenter, 2.0f, ty, tw, 12.0f);
	}
	// THE MARKER'S OWN READING while it is hovered or dragged: its name and the control's own text, over the plot's bottom edge by the handle.
	if (const std::string reading = readout(); !reading.empty()) {
		const int m = dragging_ >= 0 ? dragging_ : hover_;
		const float tw = textWidth(reading, font(kKnobReadoutSize)) + 8.0f;
		const float x = std::clamp(markerCentre(m).x - 0.5f * tw, 2.0f, std::max(2.0f, w - tw - 2.0f));
		canvas.setColor(withAlpha(kVoid, 0.88f));
		const float ry = h - 15.0f - (markerShown(7) ? kBarHeight + 3.0f : 0.0f);
		canvas.roundedRectangle(x, ry, tw, 13.0f, 3.0f);
		canvas.setColor(kInk);
		canvas.text(reading, font(kKnobReadoutSize), visage::Font::kCenter, x, ry, tw, 13.0f);
	}
}

//--------------------------------------------------------------------------------------------------//
// THE LOAD BUTTON                                                                                   //
//--------------------------------------------------------------------------------------------------//

SampleLoadButton::SampleLoadButton(std::function<void()> press) : press_(std::move(press)) {
	onMouseDown() = [this](const visage::MouseEvent&) { pressForTest(); };
	installTooltipHover(*this, *this);
}

void SampleLoadButton::draw(visage::Canvas& canvas) {
	canvas.setColor(kSurface);
	canvas.roundedRectangle(0.0f, 0.0f, width(), height(), 3.0f);
	canvas.setColor(kInk);
	canvas.text("Load", font(kKnobReadoutSize), visage::Font::kCenter, 0.0f, 0.0f, width(), height());
}

const char* SampleLoadButton::tooltipAt(visage::Point) const {
	return "Load a sample: a WAV, AIFF or FLAC file (or drop one on the picture). The patch keeps a pointer to the file, not its audio.";
}

//--------------------------------------------------------------------------------------------------//
// THE CARD                                                                                          //
//--------------------------------------------------------------------------------------------------//

SamplerCard::SamplerCard(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier)
    : GenericCard(host, id, smp::kDescriptor, notifier), notifier_(notifier) {
	SampleStrip::Roads roads;
	roads.peaks = [this] {
		void* s = sampleStorage();
		return s != nullptr ? smp::samplePeaks(s) : std::vector<float> {};
	};
	roads.label = [this] { return label(); };
	roads.load = [this](const std::string& path) { (void)loadSample(path); };
	roads.open = [this] { chooseFile(); };
	const auto at = [this](smp::Param p) -> DeviceControl& { return control(static_cast<size_t>(p)); };
	strip_ = std::make_unique<SampleStrip>(std::move(roads), at(smp::Param::Start), at(smp::Param::End), at(smp::Param::LoopStart),
	                                       at(smp::Param::LoopEnd), at(smp::Param::Loop));
	addChild(strip_.get());
	load_ = std::make_unique<SampleLoadButton>([this] { chooseFile(); });
	addChild(load_.get()); // after the picture: on top of its label row's right end
	portal::installHostPathMapper();
}

SamplerCard::~SamplerCard() = default;

visage::Bounds SamplerCard::stripBounds() const {
	const float left = bodyLeft() + kPad;
	const float top = kHeadHeight + kRowGap - bodyScroll();
	return { left, top, std::max(0.0f, bodyWidth() - 2.0f * kPad), kStripHeight };
}

void SamplerCard::resized() {
	GenericCard::resized();
	const visage::Bounds b = stripBounds();
	strip_->setBounds(b.x(), b.y(), b.width(), b.height());
	strip_->setVisible(!folded());
	load_->setBounds(b.right() - SampleLoadButton::kWidth - 2.0f, b.y() + 1.0f, SampleLoadButton::kWidth, SampleLoadButton::kHeight);
	load_->setVisible(!folded());
}

std::string sampleLabel(backplane::DeviceHost& host, DeviceInstanceId id) {
	void* s = host.containerSurfaceOf(id);
	if (s == nullptr) {
		return {};
	}
	if (std::string failed = smp::loadFailure(s); !failed.empty()) {
		return failed; // until the next good load: what was handed over and why it was not taken
	}
	std::string text = smp::sampleName(s);
	if (const std::string why = smp::unavailableReason(s); !why.empty()) {
		text += text.empty() ? why : " · " + why;
	}
	if (const std::string note = smp::locationNote(s); !note.empty()) {
		text += text.empty() ? note : " · " + note;
	}
	return text;
}

bool loadSampleInto(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const std::string& path) {
	void* s = host.containerSurfaceOf(id);
	if (s == nullptr) {
		return false;
	}
	const smp::LoadResult r = smp::loadFile(s, path);
	if (!r.ok) {
		if (notifier != nullptr) {
			notifier->say("Could not load the sample: " + r.reason);
		}
		return false;
	}
	host.bodyEdited(id);
	if (notifier != nullptr) {
		const std::string note = smp::locationNote(s);
		notifier->say("Loaded " + smp::sampleName(s) + (note.empty() ? std::string() : " (" + note + ")"));
	}
	return true;
}

std::string SamplerCard::label() const { return sampleLabel(ownHost(), deviceId()); }

bool SamplerCard::loadSample(const std::string& path) {
	if (!loadSampleInto(ownHost(), deviceId(), notifier_, path)) {
		return false;
	}
	(void)updateContent();
	return true;
}

void SamplerCard::chooseFile() {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Open sample";
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(this);
	(void)dialog_.open(o, [this](const FileDialogResult& r) { dialogAnsweredForTest(r); });
}

void SamplerCard::dialogAnsweredForTest(const FileDialogResult& r) {
	sampleDialogAnswered(ownHost(), deviceId(), notifier_, r);
	(void)updateContent();
}

void sampleDialogAnswered(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier, const FileDialogResult& r) {
	if (r.chosen()) {
		(void)loadSampleInto(host, id, notifier, feathers::utf8Of(r.path));
		return;
	}
	if (r.status != FileDialogResult::Status::Failed) {
		return; // a cancel is not a failure
	}
	if (void* s = host.containerSurfaceOf(id); s != nullptr) {
		smp::noteLoadFailure(s, smp::notLoadedLine(r.error, {}));
	}
	if (notifier != nullptr) {
		notifier->say(r.error);
	}
}

bool SamplerCard::updateContent() {
	bool moved = GenericCard::updateContent();
	// WHAT THE PICTURE DRAWS, COMPARED RATHER THAN ASSUMED: a new sample (its serial), or a new word about it.
	void* s = sampleStorage();
	const uint64_t serial = s != nullptr ? smp::sampleSerial(s) : 0;
	std::string text = label();
	if (serial != drawnSerial_ || text != drawnLabel_) {
		drawnSerial_ = serial;
		drawnLabel_ = std::move(text);
		moved = true;
	}
	if (s != nullptr) {
		smp::collect(s); // what the audio thread retired, freed on this thread's beat
	}
	const visage::Bounds b = stripBounds();
	strip_->setBounds(b.x(), b.y(), b.width(), b.height()); // the scroll moves it; setBounds de-duplicates
	moved = strip_->refresh() || moved; // a marker's modulation alone repaints the plot
	if (moved) {
		strip_->redraw();
		redraw();
	}
	return moved;
}

//--------------------------------------------------------------------------------------------------//
// THE WINDOW                                                                                        //
//--------------------------------------------------------------------------------------------------//

namespace {

void openSampleDialog(FileDialog& dialog, const visage::Frame* parent, std::function<void(const FileDialogResult&)> answered) {
	FileDialogOptions o;
	o.mode = FileDialogOptions::Mode::OpenFile;
	o.title = "Open sample";
	o.filters = { { "Audio", { "wav", "aif", "aiff", "flac" } } };
	o.parent = nativeWindowOf(parent);
	(void)dialog.open(o, std::move(answered));
}

} // namespace

SamplerExpanded::SamplerExpanded(backplane::DeviceHost& host, WidgetRegistry& registry, DeviceInstanceId id, Notifier* notifier,
                                 const device::Descriptor& desc)
    : GenericExpanded(host, registry, id, desc, notifier), notifier_(notifier) {
	SampleStrip::Roads roads;
	roads.peaks = [this] {
		void* s = sampleStorage();
		return s != nullptr ? smp::samplePeaks(s) : std::vector<float> {};
	};
	roads.label = [this] { return sampleLabel(ownHost(), deviceId()); };
	roads.load = [this](const std::string& path) {
		if (loadSampleInto(ownHost(), deviceId(), notifier_, path)) {
			(void)updateContent();
		}
	};
	roads.open = [this] { openSampleDialog(dialog_, this, [this](const FileDialogResult& r) { answered(r); }); };
	const auto at = [this](smp::Param p) -> DeviceControl& { return controlFor(static_cast<size_t>(p)); };
	strip_ = std::make_unique<SampleStrip>(std::move(roads), at(smp::Param::Start), at(smp::Param::End), at(smp::Param::LoopStart),
	                                       at(smp::Param::LoopEnd), at(smp::Param::Loop));
	addChild(strip_.get());
	load_ = std::make_unique<SampleLoadButton>([this] { openSampleDialog(dialog_, this, [this](const FileDialogResult& r) { answered(r); }); });
	addChild(load_.get());
	portal::installHostPathMapper();
}

void SamplerExpanded::answered(const FileDialogResult& r) {
	sampleDialogAnswered(ownHost(), deviceId(), notifier_, r);
	(void)updateContent();
}

void SamplerExpanded::dialogAnsweredForTest(const FileDialogResult& r) { answered(r); }

std::string SamplerExpanded::labelForTest() const { return sampleLabel(ownHost(), deviceId()); }

SamplerExpanded::~SamplerExpanded() = default;

void SamplerExpanded::resized() {
	GenericExpanded::resized();
	const float w = std::max(0.0f, static_cast<float>(width()) - 2.0f * kPad - bodyRightInset());
	strip_->setBounds(kPad, kPad, w, kStripHeight);
	strip_->setVisible(!bodyCollapsed());
	load_->setBounds(kPad + w - SampleLoadButton::kWidth - 2.0f, kPad + 1.0f, SampleLoadButton::kWidth, SampleLoadButton::kHeight);
	load_->setVisible(!bodyCollapsed());
}

bool SamplerExpanded::updateContent() {
	bool moved = GenericExpanded::updateContent();
	void* s = sampleStorage();
	const uint64_t serial = s != nullptr ? smp::sampleSerial(s) : 0;
	std::string text = sampleLabel(ownHost(), deviceId());
	if (serial != drawnSerial_ || text != drawnLabel_) {
		drawnSerial_ = serial;
		drawnLabel_ = std::move(text);
		moved = true;
	}
	if (s != nullptr) {
		smp::collect(s);
	}
	moved = strip_->refresh() || moved;
	if (moved) {
		strip_->redraw();
	}
	return moved;
}

} // namespace feathers::ui
