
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
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#include "plugin/ui/value_announce.h"
#include "plugin/ui/owltt_graph.h"
#include "plugin/ui/key_ghost.h"

#include "plugin/gui_bridge.h"
#include "plugin/ui/diagnostic.h"
#include "plugin/ui/mod_route_menu.h"
#include "fx/owltt/comb_split.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/tooltip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace feathers::ui {

uint32_t OwlttGraph::grFillColour(float gr) {
	// Reduction (negative) is the DOWN colour; boost (positive) is the UP colour. Both opaque, as the legend draws them.
	return gr < 0.0f ? kValue : kAccent;
}

namespace {

namespace owltt = feathers::fx::owltt;

/// THE FREQUENCY AXIS, BOTH WAYS, FROM ONE PAIR OF LINES.
///
/// The forward map existed and the inverse did not, which is what made the crossovers knobs. Writing
/// the inverse FORWARDS -- deriving a second formula that ought to agree -- is the exact seam that
/// has cost this file three bugs, so `xToHz` is `hzToX` read backwards and the round trip is pinned
/// by a case rather than by inspection.
constexpr float kAxisLoHz = 20.0f;
constexpr float kAxisHiHz = 20000.0f;

float axisPosition(float hz) {
	return std::clamp(std::log2(hz / kAxisLoHz) / std::log2(kAxisHiHz / kAxisLoHz), 0.0f, 1.0f);
}

float hzToX(float hz, const visage::Bounds& box) {
	return box.x() + axisPosition(hz) * box.width();
}

float xToHz(float x, const visage::Bounds& box) {
	const float t =
	    box.width() > 0.0f ? std::clamp((x - box.x()) / box.width(), 0.0f, 1.0f) : 0.0f;
	return kAxisLoHz * std::pow(2.0f, t * std::log2(kAxisHiHz / kAxisLoHz));
}


/// **A THRESHOLD AS A HEIGHT: THE PARAMETER'S OWN 0..1, bottom to top.** The compressor maps the parameter to its
/// internal `0.2 + 0.8 t` (`BandCompressor::setThresholdDown`), which is 48 dB of range below full scale, so the
/// parameter IS the position on the 48 dB window. This used to read the parameter as if it were already the internal
/// number, which drew the default (0.5) at 37% of the height and could never reach below 0.2.
float thresholdToY(float threshold, const visage::Bounds& xover) {
	const float t = std::clamp(threshold, 0.0f, 1.0f);
	return xover.bottom() - t * xover.height();
}

/// Map a y-position within the crossover box to a threshold value (0.2..1.0).
/// WHERE A BAND'S RATIO AND LEVEL STRIPS LIVE — asked once, by both the drawing and the hit test.
///
/// THESE WERE TWO SETS OF NUMBERS AND THEY DISAGREED. The draw put the strips at 0.70..0.85 and
/// 0.85..1.00 of the band; the hit test looked for them at 0.33..0.67. So the visible strips hit
/// NOTHING -- the yellow bars did not seem draggable -- and the middle of the band,
/// where the GR meter is drawn, silently dragged ratio and level instead. One bug the hand can see
/// and one it cannot.
///
/// Sixth instance this week of two places that must agree about one fact, and the fix is the one
/// that has held every time: not making the numbers match, but having ONE number.
struct StripSpan {
	float x0;
	float mid;
	float x1;
};

/// IS THIS PRESS ABOUT THE ROUTE OR ABOUT THE VALUE — asked once, by the drag and by the
/// double-click both.
///
/// `Knob::mappable`'s question in this file's terms: armed, allowed to reach this control, and Alt
/// not held to bypass. It was written inline in the drag branch, and the double-click added beside
/// it needed the same answer — which is how a second copy gets written, and this file has already
/// paid for two of those in one week. One predicate, so the two gestures cannot come to disagree
/// about whether a source is armed.
inline bool routeGestureWanted(const device::Modulatable& ctrl, const visage::MouseEvent& e) {
	return !e.isAltDown() && ctrl.display().routable;
}


inline StripSpan stripSpanOf(float regionX0, float regionX1) {
	const float w = regionX1 - regionX0;
	return { regionX0 + w * 0.70f, regionX0 + w * 0.85f, regionX0 + w * 1.00f };
}

/// WHERE A THRESHOLD BAR'S HANDLE RING SITS — one definition, asked by the drawing AND the hit test.
///
/// TWO NUMBERS THAT MUST AGREE, so they are one number. They arrived as two identical copies, and
/// this file has now produced that shape eight times in a week; the copies are never wrong on the
/// day they are written, they are wrong on the day one of them is edited.
///
/// AND THE RINGS STAY OUT OF THE STRIPS' SPAN, which is a correctness constraint rather than a
/// tidiness one. `hitTestThreshold` gives the strips the band's right 30% at EVERY height, so a ring
/// drawn inside that span is drawn and ungrabbable — the hit test has already given its pixels away
/// before the bar is asked. As written, the lower ring sat at 0.75 of the band and the strips begin
/// at 0.70. So the pair is placed inside what the bars actually keep, derived from `stripSpanOf`
/// rather than from a remembered 0.70: if the strips ever widen, the rings move with them.
struct RingPair {
	float threshold;
	float bandwidth;
};

inline RingPair ringXsOf(float regionX0, float regionX1) {
	const float usable = stripSpanOf(regionX0, regionX1).x0 - regionX0;
	return { regionX0 + usable * 0.20f, regionX0 + usable * 0.42f };
}

/// THE RATIO TRACK the two thumbs slide along, left to right for ratio 0..1: across the bars' part of the band, clear of
/// the strips.
struct TrackSpan {
	float x0;
	float x1;
};

inline TrackSpan ratioTrackOf(float regionX0, float regionX1) {
	const float usable = stripSpanOf(regionX0, regionX1).x0 - regionX0;
	return { regionX0 + usable * 0.08f, regionX0 + usable * 0.94f };
}

/// HOW FAR A THUMB SITS OFF ITS BAR, pixels: the orange one above the threshold bar, the blue one below the bandwidth bar.
constexpr float kThumbOffset = 8.0f;
constexpr float kThumbHalf = 5.0f;


/// A HANDLE RING AT A CENTRE — because `visage::Canvas::circle` does not take one.
///
/// `circle(x, y, width)` and `ring(x, y, width, thickness)` take the TOP-LEFT of the bounding box.
/// Every other caller in this editor knows that and writes `circle(cx - r, cy - r, r * 2)`:
/// celestial.cpp, value_box.cpp, harm_scope.cpp, mseg_card.cpp, perform_stage.cpp. The OWLTT rings
/// arrived passing the centre straight through, so all twelve of them drew four pixels down and
/// right of the thing they sit on.
///
/// IT SHOWED AS mystery handles below the band view that did not seem to move or control anything,
/// and both halves of that are the one offset. A strip's ring sits at its VALUE, so a strip
/// near the bottom put its ring at `xover.bottom()` — and drawn from there as a top-left, the whole
/// ring rendered BELOW the graph. Outside the box, `hitTestThreshold` returns `kNone` before it looks
/// at anything, so the ring was also unreachable. Drawn out of the box it is grabbable in.
///
/// A FUNCTION RATHER THAN THE SUBTRACTION REPEATED EIGHT TIMES. The convention is the trap; writing
/// it once is the only fix that does not depend on the next person having read this comment.
inline void ringAt(visage::Canvas& canvas, float cx, float cy, float radius) {
	canvas.circle(cx - radius, cy - radius, radius * 2.0f);
}

inline void ringOutlineAt(visage::Canvas& canvas, float cx, float cy, float radius, float thickness) {
	canvas.ring(cx - radius, cy - radius, radius * 2.0f, thickness);
}

/// KEEP A HANDLE'S CENTRE FAR ENOUGH INSIDE THE PLOT THAT ALL OF IT IS REACHABLE.
///
/// HARM ALREADY PAID FOR THIS AND SAID SO (`harm_scope.cpp:324`): *"the extreme of its range -- Level
/// 0, Depth 1 -- sat half outside the plot, and `gripAt` refuses a point the plot does not contain,
/// so THE CONTROL WAS UNREACHABLE EXACTLY WHERE A HAND MOST WANTS IT: at the end of its travel, which
/// is where you go to bring it back."*
///
/// The same thing is true here for the same reason. A strip's ring sits at its VALUE, so at 0 the
/// centre lands on `xover.bottom()` and at 1 on `xover.y()` — and `hitTestThreshold` opens with
/// `xover.contains(pos)`, which a point on the bottom edge fails. A control that cannot be grabbed at
/// either end of its travel is one you cannot drag back from the end you just dragged it to.
inline float ringYInside(float y, const visage::Bounds& box) {
	return std::clamp(y, box.y() + OwlttGraph::kRingRadius, box.bottom() - OwlttGraph::kRingRadius);
}

/// WHERE A BAND'S TWO BARS SIT, as threshold values — the DSP's own relation, written once.
///
/// `owltt.cpp` computes `thresholdUp = thresholdDown + 0.6 * bandwidth`. So the param spelled
/// `Threshold` IS the DOWN threshold and belongs at the LOWER edge, and the card had it the other
/// way up: it drew Threshold at the TOP and subtracted to find the bottom, which made the picture
/// claim the wrong edge was the thing the parameter names.
///
/// THE MERGE THAT BROUGHT THE FIX IS WHY THIS IS A FUNCTION. The swap arrived from another session
/// and landed in `draw` and in the two drag branches; `hitTestThreshold` kept the OLD relation,
/// because the conflict there was about something else entirely and resolving it preserved the half
/// nobody was looking at. The bars were then DRAWN from one formula and GRABBED by another — the
/// ninth instance of two-places-must-agree in this file this week, and the first one produced by a
/// merge rather than by an edit.
///
/// Clamped exactly where the drawing clamped: the lower edge floors at 0.2 (the bottom of the box's
/// threshold sweep) and the upper ceilings at 1.0, so a wide gap at a high threshold does not draw
/// off the top.
///
/// **THE RELATION AS THE DEVICE HAS IT NOW: THE UP THRESHOLD LIES BELOW THE DOWN ONE** (`BandCompressor::setBandwidth`:
/// `thresholdUp = max(0.2, thresholdDown - 0.6 * bandwidth)`, in the internal 0.2..1 units, which is `t - 0.75 bw` in
/// the parameter's). The comment above describes the opposite sign, which an earlier DSP had; the picture kept it, so
/// the bandwidth bar was drawn above the threshold bar and the orange (downward) edge on the wrong side of the blue.
struct BarPair {
	float down; ///< the DOWN threshold: downward compression acts above it
	float up;   ///< the UP threshold: upward compression acts below it
};

inline BarPair barValuesOf(float threshold, float bandwidth) {
	const float down = std::clamp(threshold, 0.0f, 1.0f);
	return { down, owltt::BandCompressor::upThresholdKnobOf(down, bandwidth) };
}


float yToThreshold(float y, const visage::Bounds& xover) {
	return std::clamp((xover.bottom() - y) / xover.height(), 0.0f, 1.0f);
}


struct BandParamIndices {
	size_t threshold;
	size_t bandwidth;
	size_t ratio;
	size_t level;
	size_t downRatio;
	size_t upRatio;
};

static constexpr std::array<BandParamIndices, 3> kBandParams = {{
    {static_cast<size_t>(owltt::Param::LowThreshold), static_cast<size_t>(owltt::Param::LowBandwidth),
     static_cast<size_t>(owltt::Param::LowRatio), static_cast<size_t>(owltt::Param::LowLevel),
     static_cast<size_t>(owltt::Param::LowDownRatio), static_cast<size_t>(owltt::Param::LowUpRatio)},
    {static_cast<size_t>(owltt::Param::MidThreshold), static_cast<size_t>(owltt::Param::MidBandwidth),
     static_cast<size_t>(owltt::Param::MidRatio), static_cast<size_t>(owltt::Param::MidLevel),
     static_cast<size_t>(owltt::Param::MidDownRatio), static_cast<size_t>(owltt::Param::MidUpRatio)},
    {static_cast<size_t>(owltt::Param::HighThreshold), static_cast<size_t>(owltt::Param::HighBandwidth),
     static_cast<size_t>(owltt::Param::HighRatio), static_cast<size_t>(owltt::Param::HighLevel),
     static_cast<size_t>(owltt::Param::HighDownRatio), static_cast<size_t>(owltt::Param::HighUpRatio)},
}};


} // namespace

OwlttGraph::OwlttGraph(backplane::DeviceHost& host, DeviceInstanceId id, Notifier* notifier)
    : host_(host), device_(id), notifier_(notifier) {
	(void)notifier_;
	// **PRESS, DRAG, RELEASE ARE ONE ROAD FOR EVERY HANDLE.** A handle that is a `ModHandle` (the crossovers, each band's
	// threshold and bandwidth rings, and the two ratio thumbs) takes the modulation menu on a secondary press, a route
	// gesture when a source is armed or Alt is held over its stroke, and a value drag otherwise; the strips keep the
	// plot's own vertical route gesture. A double click resets the value (or drops the route when a source is armed).
	onMouseDown() = [this](const visage::MouseEvent& e) {
#ifdef FEATHERS_DIAGNOSTIC
		diagnostic::plotPressed(e.position.x, e.position.y,
		                        static_cast<int>(hitTestThreshold(e.position)), width(), height());
#endif
		const auto hit = hitTestThreshold(e.position);
		if (hit == ThresholdHit::kNone) {
			return;
		}
		auto& ctrl = controlForHit(hit);
		ModHandle* mod = modForHit(hit);
		if (mod != nullptr && e.shouldTriggerPopup() && mod->showMenu(*this)) {
			return;
		}

		if (e.repeatClickCount() >= 2) {
			if (routeGestureWanted(ctrl, e)) {
				ctrl.dropRoute();
			}
			else {
				ctrl.resetToDefault();
			}
			redraw();
			return;
		}

		dragState_.active = true;
		dragState_.hit = hit;
		dragState_.startY = e.position.y;

		if (mod != nullptr) {
			const visage::Point c = centreOfHit(hit);
			const size_t axis = mod->routeAxisFor(e.isAltDown(), e.position, c.x, c.y);
			if (axis != ModHandle::npos) {
				dragState_.routeDragging = true;
				mod->beginRoute(axis, e);
				redraw();
				return;
			}
		}
		if (routeGestureWanted(ctrl, e)) {
			dragState_.routeDragging = true;
			const float routeBefore = ctrl.display().amount;
			dragState_.routeAnchorAmount =
			    (routeBefore != 0.0f) ? routeBefore : Knob::kRouteSeedAmount;
			dragState_.routeDragRange = Knob::kRouteDragRange;
			dragState_.maxRouteAmount = device::kMaxAmount;
			ctrl.beginAmountGesture();
			ctrl.setAmount(dragState_.routeAnchorAmount);
		}
		else {
			dragState_.routeDragging = false;
			dragState_.pair = nullptr;
			if (isThresholdHit(hit)) {
				// THE TOP BAR WRITES THE THRESHOLD AND ITS BAND'S BANDWIDTH, so the two are ONE gesture: one undo step, and each
				// parameter's own begin and end for the host.
				const size_t band = bandForHit(hit);
				const owltt::EffectiveBand eff = effective(band);
				dragState_.upHeld = owltt::BandCompressor::upThresholdKnobOf(eff.threshold, eff.bandwidth);
				dragState_.pair = &control(kBandParams[band].bandwidth);
				dragState_.history = ctrl.recordsInto();
				if (dragState_.history != nullptr) {
					dragState_.history->beginGroup("Threshold");
				}
				dragState_.pair->beginGesture();
			}
			ctrl.beginGesture();
		}
	};

	// THE HOVER ROAD: repaint only when a tooltip appears, moves or goes (a hover must not repaint the plot every pixel).
	onMouseMove() = [this](const visage::MouseEvent& e) {
		hover_ = e.position;
		hovering_ = true;
		const bool had = tipShown_;
		tipShown_ = tooltipAt(hover_) != nullptr;
		if (had || tipShown_) {
			++hoverRedraws_;
			redraw();
		}
	};
	onMouseExit() = [this](const visage::MouseEvent&) {
		hovering_ = false;
		if (tipShown_) {
			tipShown_ = false;
			++hoverRedraws_;
			redraw();
		}
	};

	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (!dragState_.active) {
			return;
		}
		auto& ctrl = controlForHit(dragState_.hit);
		const visage::Bounds xover = barArea();
		ModHandle* mod = modForHit(dragState_.hit);

		if (dragState_.routeDragging && mod != nullptr && mod->routing()) {
			mod->dragRoute(e);
			redraw();
			return;
		}
		if (dragState_.hit == ThresholdHit::kLowCrossover || dragState_.hit == ThresholdHit::kHighCrossover) {
			if (combMode()) {
				// IN COMB the handle is the knob on its own lane scale, and with Key Track on its ratio snaps to the detents.
				const bool high = dragState_.hit == ThresholdHit::kHighCrossover;
				double knob = combLaneKnob(e.position.x, high);
				if (control(static_cast<size_t>(owltt::Param::KeyTrack)).value() >= 0.5) {
					knob = owltt::combKnobOfRatio(owltt::combSnapRatio(owltt::combRatioOfKnob(knob, high)), high);
				}
				ctrl.setValue(knob);
				redraw();
				return;
			}
			ctrl.setValue(static_cast<double>(xToHz(e.position.x, plot())));
			redraw();
			return;
		}

		if (dragState_.routeDragging) {
			const float travel = (dragState_.startY - e.position.y) / dragState_.routeDragRange;
			ctrl.setAmount(std::clamp(dragState_.routeAnchorAmount + travel,
			                           -dragState_.maxRouteAmount, dragState_.maxRouteAmount));
		}
		else if (isBandwidthHit(dragState_.hit)) {
			// THE UP BAR: where it is dragged to is the UP threshold; the bandwidth is how far that lies below the
			// threshold bar, so the threshold bar does not move.
			const size_t band = bandForHit(dragState_.hit);
			const owltt::EffectiveBand eff = effective(band);
			const float wantedUp = yToThreshold(e.position.y, xover);
			const float wantedBandwidth = owltt::BandCompressor::bandwidthForUpKnob(eff.threshold, wantedUp);
			ctrl.setValue(owltt::bandValueForEffective(wantedBandwidth, shiftFor(Handle::BandwidthBar)));
		}
		else if (isThresholdHit(dragState_.hit)) {
			// **THE TOP BAR MOVES ALONE: THE UP THRESHOLD STAYS WHERE IT WAS.** The engine defines the up threshold from the down one and
			// the bandwidth, so writing the threshold alone would slide the lower bar with it. The drag writes the bandwidth that holds
			// the up threshold still (`BandCompressor::bandwidthForUpKnob`, the engine's own mapping), as one gesture. The top bar stops
			// at the up threshold (bandwidth 0); once the bandwidth reaches its maximum the up threshold follows it.
			const size_t band = bandForHit(dragState_.hit);
			float wanted = yToThreshold(e.position.y, xover);
			wanted = std::max(wanted, dragState_.upHeld);
			ctrl.setValue(owltt::bandValueForEffective(wanted, shiftFor(Handle::ThresholdBar)));
			const float bandwidth = owltt::BandCompressor::bandwidthForUpKnob(wanted, dragState_.upHeld);
			control(kBandParams[band].bandwidth).setValue(owltt::bandValueForEffective(bandwidth, shiftFor(Handle::BandwidthBar)));
		}
		else if (isRatioTrimHit(dragState_.hit)) {
			// A THUMB IS DRAGGED ALONG ITS BAR: the x is the wanted ratio of that direction; the trim stored is what, on top
			// of the band's effective ratio, lands it there.
			const size_t band = bandForHit(dragState_.hit);
			const Track track = ratioTrack(band);
			const float wanted = track.x1 > track.x0 ? std::clamp((e.position.x - track.x0) / (track.x1 - track.x0), 0.0f, 1.0f) : 0.0f;
			ctrl.setValue(owltt::bandValueForEffective(wanted, effective(band).ratio - 0.5f));
		}
		else {
			const float t = std::clamp((xover.bottom() - e.position.y) / xover.height(), 0.0f, 1.0f);
			const Handle which = (dragState_.hit == ThresholdHit::kLowRatio
			                      || dragState_.hit == ThresholdHit::kMidRatio
			                      || dragState_.hit == ThresholdHit::kHighRatio)
			                         ? Handle::RatioStrip
			                         : Handle::LevelStrip;
			ctrl.setValue(owltt::bandValueForEffective(t, shiftFor(which)));
		}
	};

	onMouseUp() = [this](const visage::MouseEvent& /*e*/) {
		if (!dragState_.active) {
			return;
		}
		auto& ctrl = controlForHit(dragState_.hit);
		ModHandle* mod = modForHit(dragState_.hit);
		if (dragState_.routeDragging && mod != nullptr && mod->routing()) {
			mod->endRoute();
		}
		else if (dragState_.routeDragging) {
			const float amount = std::abs(ctrl.display().amount) < 0.05f ? 0.0f : ctrl.display().amount;
			if (amount != ctrl.display().amount) {
				ctrl.setAmount(amount);
			}
			ctrl.endAmountGesture();
		}
		else {
			ctrl.endGesture();
			announceControl(*this, ctrl);
			if (dragState_.pair != nullptr) {
				dragState_.pair->endGesture();
				announceControl(*this, *dragState_.pair);
				dragState_.pair = nullptr;
				if (dragState_.history != nullptr) {
					dragState_.history->endGroup();
					dragState_.history = nullptr;
				}
			}
		}
		dragState_.active = false;
		dragState_.hit = ThresholdHit::kNone;
		dragState_.routeDragging = false;
	};
}

std::string OwlttGraph::frequencyText(float hz) {
	// HOW A PLAYER READS A CROSSOVER, not how a float prints. Below a kHz the integer is what matters
	// and a decimal is noise; above it, one decimal is what distinguishes 2.0 from 2.4 kHz.
	char out[24] = {};
	if (hz < 1000.0f) {
		std::snprintf(out, sizeof(out), "%d Hz", static_cast<int>(std::lround(hz)));
	}
	else {
		std::snprintf(out, sizeof(out), "%.1f kHz", static_cast<double>(hz) / 1000.0);
	}
	return out;
}

OwlttGraph::BottomText OwlttGraph::bottomText() const {
	BottomText out;
	const visage::Bounds xover = barArea();
	const visage::Bounds whole = plot();
	const visage::Font face = font(kKnobReadoutSize);
	const auto widthOf = [&face](const std::string& s) { return face.stringWidth(std::u32string(s.begin(), s.end())); };
	constexpr float kRowHeight = 12.0f;

	// THE LETTERS, where the meters put them: under each half of the band's gain-reduction column (the central third
	// of the band), centred — and only when a half is wide enough to hold one, as before.
	const bool ms = control(static_cast<size_t>(owltt::Param::StereoMode)).value() >= 0.5;
	const float xLow = bandEdge(0);
	const float xHigh = bandEdge(1);
	const std::array<std::pair<float, float>, 3> bands { std::pair { xover.x(), xLow }, std::pair { xLow, xHigh },
		                                                 std::pair { xHigh, xover.right() } };
	for (size_t b = 0; b < bands.size(); ++b) {
		const float regionW = bands[b].second - bands[b].first;
		if (regionW <= 0.0f) {
			continue;
		}
		const float grX0 = bands[b].first + regionW * 0.33f;
		const float grW = regionW * 0.34f;
		const float halfW = std::max(0.0f, (grW - kMeterSplitGap) * 0.5f);
		if (halfW < 8.0f) {
			continue;
		}
		for (size_t c = 0; c < 2; ++c) {
			const float glyph = widthOf(ms ? (c == 0 ? "M" : "S") : (c == 0 ? "L" : "R"));
			const float cell = grX0 + static_cast<float>(c) * (halfW + kMeterSplitGap);
			out.letters.push_back({ cell + (halfW - glyph) * 0.5f, xover.bottom() - 13.0f, glyph, kRowHeight });
			out.letterBand.push_back(b);
		}
	}
	// IN COMB EACH COLUMN IS HEADED BY ITS HARMONIC CLASS, centred at the top of the bars' area; nothing on the plot then claims a range of frequency.
	if (combMode()) {
		const bool harmonic = control(static_cast<size_t>(owltt::Param::KeyTrack)).value() >= 0.5 && noteHz() > 0.0;
		const std::array<std::string, 3> names = owltt::combBandNames(owltt::combRatioOfKnob(control(static_cast<size_t>(owltt::Param::LowCrossover)).value(), false),
		                                                              owltt::combRatioOfKnob(control(static_cast<size_t>(owltt::Param::HighCrossover)).value(), true), harmonic);
		const std::array<std::pair<float, float>, 3> columns { std::pair { xover.x(), xLow }, std::pair { xLow, xHigh },
			                                                   std::pair { xHigh, xover.right() } };
		for (size_t b = 0; b < columns.size(); ++b) {
			out.classText[b] = names[b];
			const float w = widthOf(out.classText[b]);
			// The card has no lane, and its top row is the combined reduction's and f0's: its headings take the row below.
			const float y = rail().width() > 0.0f ? xover.y() + 2.0f : xover.y() + 16.0f;
			out.classLabel[b] = { (columns[b].first + columns[b].second - w) * 0.5f, y, w, kRowHeight };
		}
	}

	// THE LABELS: inboard of their line on the side with room, on the bottom row — and up a row at a time while
	// they would touch a letter or the label already placed. A pixel of air either side counts as touching.
	const auto touches = [](const visage::Bounds& a, const visage::Bounds& b) {
		return a.x() - 1.0f < b.right() && b.x() - 1.0f < a.right() && a.y() < b.bottom() && b.y() < a.bottom();
	};
	const std::array<float, 2> edges { xLow, xHigh };
	// **THE READOUT STANDS BESIDE ITS CORNER.** In the window that is beside the handle in the lane: right of the ring, flipping to its
	// left when it would leave the plot or touch the other handle or label. On the card, which has no lane, it is at the top of the
	// plot beside the crossover line, on the line's left, where the bar rings and the saturation lights are not (the lights sit
	// right of a line); it flips right on the same conditions. The obstacles are the handles, the other label, the clip square,
	// the combined-reduction text and the lights, so nothing is drawn over a label.
	std::vector<visage::Bounds> fixed;
	for (size_t b = 0; b < 3; ++b) {
		if (!out.classText[b].empty()) {
			fixed.push_back(out.classLabel[b]); // the headings are obstacles to the f0 readout
		}
	}
	const visage::Bounds lane = rail();
	if (lane.width() > 0.0f) {
		for (size_t h = 0; h < 2; ++h) {
			const visage::Point c = crossoverHandle(h);
			fixed.push_back({ c.x - 8.0f, c.y - 8.0f, 16.0f, 16.0f });
		}
		fixed.push_back(readoutBounds());
		// A ROUTED HANDLE'S AMOUNT EXTENT AND ITS LIVE DOT ARE DRAWN IN THE LANE TOO, so the label keeps off them: it takes the other side
		// of the handle than the stroke runs to.
		for (size_t h = 0; h < 2; ++h) {
			const ModHandlePlan plan = crossoverModPlan(h);
			if (plan.axes.empty()) {
				continue;
			}
			const ModAxisPlan& axis = plan.axes[0];
			if (axis.hasStroke) {
				fixed.push_back({ axis.strokeLo - 2.0f, lane.y(), axis.strokeHi - axis.strokeLo + 4.0f, lane.height() });
			}
			if (axis.hasDot) {
				fixed.push_back({ axis.dot - 5.0f, lane.y(), 10.0f, lane.height() });
			}
		}
	}
	else {
		fixed.push_back(readoutBounds()); // the combined reduction beside the clip square
		for (const float left : { whole.x(), xLow, xHigh }) {
			fixed.push_back({ left + 3.0f, xover.y() + 3.0f, 8.0f, 8.0f }); // a band's saturation light
		}
	}
	for (size_t which = 0; which < 2; ++which) {
		// IN COMB the readouts are the two tooth spacings: a ratio to the note while one is tracked, else Hz.
		if (combMode()) {
			const bool high = which == 1;
			const double knob = control(static_cast<size_t>(high ? owltt::Param::HighCrossover : owltt::Param::LowCrossover)).value();
			const double note = noteHz();
			out.frequencyText[which] = std::string(high ? "f2 " : "f1 ")
			                           + (note > 0.0 ? owltt::combRatioText(owltt::combRatioOfKnob(knob, high)) : frequencyText(static_cast<float>(owltt::combSpacingHz(knob, high))));
		}
		else {
			// THE HANDLE'S OWN VALUE: while a note is tracked, the offset from it (the knob's words); else its Hz.
			DeviceControl& c = control(static_cast<size_t>(which == 0 ? owltt::Param::LowCrossover : owltt::Param::HighCrossover));
			out.frequencyText[which] = noteHz() > 0.0 ? std::string(which == 0 ? "f1 " : "f2 ") + c.text()
			                                          : frequencyText(static_cast<float>(c.value()));
		}
		const float w = widthOf(out.frequencyText[which]);
		const float y = lane.width() > 0.0f ? lane.y() + (lane.height() - kRowHeight) * 0.5f : whole.y() + 2.0f;
		const float anchor = lane.width() > 0.0f ? crossoverHandle(which).x : edges[which];
		const float gap = lane.width() > 0.0f ? 10.0f : 4.0f;
		const auto fits = [&](const visage::Bounds& b) {
			if (b.x() < whole.x() + 1.0f || b.right() > whole.right() - 1.0f || b.bottom() > xover.bottom() - 14.0f) {
				return false;
			}
			for (const visage::Bounds& o : fixed) {
				if (touches(b, o)) {
					return false;
				}
			}
			return which == 0 || !touches(b, out.frequency[0]);
		};
		// THE PREFERRED SIDE, THEN THE OTHER, THEN A ROW DOWN on either — a corner crowded against its neighbour steps down rather
		// than over it.
		out.frequency[which] = { anchor, y, w, kRowHeight };
		bool placed = false;
		for (int row = 0; row < (lane.width() > 0.0f ? 1 : 3) && !placed; ++row) { // the lane has one row; stepping down would enter the headers
			for (int side = 0; side < 2 && !placed; ++side) {
				const bool right = (lane.width() > 0.0f) == (side == 0);
				const visage::Bounds b { right ? anchor + gap : anchor - gap - w, y + static_cast<float>(row) * 13.0f, w, kRowHeight };
				if (fits(b)) {
					out.frequency[which] = b;
					placed = true;
				}
			}
		}
	}
	return out;
}

visage::Bounds OwlttGraph::plot() const {
	// ITS OWN RECTANGLE, IN ITS OWN COORDINATES. The card used to pass `plot()` in CARD
	// space and translate every press by hand; a frame that owns the plot has nothing to translate.
	return { 0.0f, 0.0f, width(), height() };
}

DeviceControl& OwlttGraph::control(size_t index) const {
	if (controls_[index] == nullptr) {
		controls_[index] = std::make_unique<DeviceControl>(host_, device_, owltt::kDescriptor, index);
	}
	return *controls_[index];
}

void OwlttGraph::setModulation(ModState* mod, EditHistory* history) {
	// EVERY ADAPTER, including the ones no widget holds — the graph's handles ARE its widgets, and
	// each reaches its control through one of these. HARM shipped without the equivalent line and
	// could not be modulated at all.
	for (size_t i = 0; i < controls_.size(); ++i) {
		control(i).setModulation(mod, history);
	}
	refreshWatch();
}

void OwlttGraph::refreshWatch() {
	ModState* state = routingStateOf(control(static_cast<size_t>(owltt::Param::LowThreshold)));
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

/// THE HANDLES' CONTROLS, in one list: the two crossovers, then each band's six.
bool OwlttGraph::modulationMoved() {
	std::array<double, 20> now {};
	size_t n = 0;
	now[n++] = control(static_cast<size_t>(owltt::Param::LowCrossover)).normalizedModulated();
	now[n++] = control(static_cast<size_t>(owltt::Param::HighCrossover)).normalizedModulated();
	for (size_t b = 0; b < 3; ++b) {
		for (const size_t p : { kBandParams[b].threshold, kBandParams[b].bandwidth, kBandParams[b].ratio,
		                        kBandParams[b].level, kBandParams[b].downRatio, kBandParams[b].upRatio }) {
			now[n++] = control(p).normalizedModulated();
		}
	}
	const bool moved = haveModulated_ && now != drawnModulated_;
	drawnModulated_ = now;
	haveModulated_ = true;
	return moved;
}

DeviceControl& OwlttGraph::controlForHit(ThresholdHit hit) const {
	const size_t band = bandForHit(hit);
	switch (hit) {
	case ThresholdHit::kLowBandwidth:
	case ThresholdHit::kMidBandwidth:
	case ThresholdHit::kHighBandwidth:
		return control(kBandParams[band].bandwidth);
	case ThresholdHit::kLowThreshold:
	case ThresholdHit::kMidThreshold:
	case ThresholdHit::kHighThreshold:
		return control(kBandParams[band].threshold);
	case ThresholdHit::kLowCrossover:
		return control(static_cast<size_t>(owltt::Param::LowCrossover));
	case ThresholdHit::kHighCrossover:
		return control(static_cast<size_t>(owltt::Param::HighCrossover));
	case ThresholdHit::kLowRatio:
	case ThresholdHit::kMidRatio:
	case ThresholdHit::kHighRatio:
		return control(kBandParams[band].ratio);
	case ThresholdHit::kLowLevel:
	case ThresholdHit::kMidLevel:
	case ThresholdHit::kHighLevel:
		return control(kBandParams[band].level);
	case ThresholdHit::kLowDownRatio:
	case ThresholdHit::kMidDownRatio:
	case ThresholdHit::kHighDownRatio:
		return control(kBandParams[band].downRatio);
	case ThresholdHit::kLowUpRatio:
	case ThresholdHit::kMidUpRatio:
	case ThresholdHit::kHighUpRatio:
		return control(kBandParams[band].upRatio);
	default:
		return control(0);
	}
}

size_t OwlttGraph::bandForHit(ThresholdHit hit) const {
	switch (hit) {
	case ThresholdHit::kLowBandwidth:
	case ThresholdHit::kLowThreshold:
	case ThresholdHit::kLowRatio:
	case ThresholdHit::kLowLevel:
	case ThresholdHit::kLowDownRatio:
	case ThresholdHit::kLowUpRatio:
		return 0;
	case ThresholdHit::kMidBandwidth:
	case ThresholdHit::kMidThreshold:
	case ThresholdHit::kMidRatio:
	case ThresholdHit::kMidLevel:
	case ThresholdHit::kMidDownRatio:
	case ThresholdHit::kMidUpRatio:
		return 1;
	case ThresholdHit::kHighBandwidth:
	case ThresholdHit::kHighThreshold:
	case ThresholdHit::kHighRatio:
	case ThresholdHit::kHighLevel:
	case ThresholdHit::kHighDownRatio:
	case ThresholdHit::kHighUpRatio:
		return 2;
	default:
		return 0;
	}
}

owltt::EffectiveBand OwlttGraph::effective(size_t band) const {
	owltt::BandParams params {};
	params.threshold = static_cast<float>(control(kBandParams[band].threshold).value());
	params.ratio = static_cast<float>(control(kBandParams[band].ratio).value());
	params.bandwidth = static_cast<float>(control(kBandParams[band].bandwidth).value());
	params.level = static_cast<float>(control(kBandParams[band].level).value());
	params.downRatio = static_cast<float>(control(kBandParams[band].downRatio).value());
	params.upRatio = static_cast<float>(control(kBandParams[band].upRatio).value());

	owltt::Settings globals {};
	globals.threshold = static_cast<float>(control(static_cast<size_t>(owltt::Param::Threshold)).value());
	globals.ratio = static_cast<float>(control(static_cast<size_t>(owltt::Param::Ratio)).value());
	globals.bandwidth = static_cast<float>(control(static_cast<size_t>(owltt::Param::Bandwidth)).value());
	return owltt::effectiveBandOf(params, globals);
}

float OwlttGraph::shiftFor(Handle handle) const {
	// WHICH GLOBAL DISPLACES THIS HANDLE, so a drag can subtract it back out. Asked of the same three
	// functions the engine's shift comes from rather than restated as `value - 0.5`.
	owltt::Settings globals {};
	globals.threshold = static_cast<float>(control(static_cast<size_t>(owltt::Param::Threshold)).value());
	globals.ratio = static_cast<float>(control(static_cast<size_t>(owltt::Param::Ratio)).value());
	globals.bandwidth = static_cast<float>(control(static_cast<size_t>(owltt::Param::Bandwidth)).value());
	switch (handle) {
	case Handle::ThresholdBar:
		return owltt::thresholdShiftOf(globals);
	case Handle::BandwidthBar:
		return owltt::bandwidthShiftOf(globals);
	case Handle::RatioStrip:
		return owltt::ratioShiftOf(globals);
	case Handle::LevelStrip:
	default:
		// LEVEL HAS NO GLOBAL PARTNER, so its drag is unshifted. Returned rather than special-cased
		// at the call site, so the drag reads the same for all four.
		return 0.0f;
	}
}

OwlttGraph::BarYs OwlttGraph::barYs(size_t band) const {
	const owltt::EffectiveBand eff = effective(band);
	const BarPair values = barValuesOf(eff.threshold, eff.bandwidth);
	const visage::Bounds bars = barArea();
	return { thresholdToY(values.down, bars), thresholdToY(values.up, bars) };
}

visage::Point OwlttGraph::ringCentre(size_t band, Handle handle) const {
	const visage::Bounds xover = barArea();
	const float x0 = band == 0 ? xover.x() : bandEdge(band - 1);
	const float x1 = band == 2 ? xover.right() : bandEdge(band);

	if (handle == Handle::BandwidthBar || handle == Handle::ThresholdBar) {
		const BarYs ys = barYs(band);
		const RingPair rings = ringXsOf(x0, x1);
		const bool bandwidth = handle == Handle::BandwidthBar;
		return { bandwidth ? rings.bandwidth : rings.threshold,
			     ringYInside(bandwidth ? ys.bandwidth : ys.threshold, xover) };
	}

	if (handle == Handle::DownRatio || handle == Handle::UpRatio) {
		// THE THUMBS: x is the direction's ratio along the track, y is a fixed step off its bar - above the threshold
		// bar for the downward compressor, below the bandwidth bar for the upward one - so the two can never sit on
		// each other, whatever the gap.
		const BarYs ys = barYs(band);
		const owltt::EffectiveBand eff = effective(band);
		const TrackSpan track = ratioTrackOf(x0, x1);
		const bool down = handle == Handle::DownRatio;
		const float ratio = down ? eff.ratioDown : eff.ratioUp;
		return { track.x0 + ratio * (track.x1 - track.x0),
			     ringYInside(down ? ys.threshold - kThumbOffset : ys.bandwidth + kThumbOffset, xover) };
	}

	const StripSpan strip = stripSpanOf(x0, x1);
	const bool ratio = handle == Handle::RatioStrip;
	const owltt::EffectiveBand eff = effective(band);
	const float value = ratio ? eff.ratio : eff.level;
	return { ratio ? (strip.x0 + strip.mid) * 0.5f : (strip.mid + strip.x1) * 0.5f,
		     ringYInside(xover.bottom() - value * xover.height(), xover) };
}

OwlttGraph::ThresholdHit OwlttGraph::hitFor(size_t band, Handle handle) const {
	static constexpr ThresholdHit kTable[3][6] = {
		{ ThresholdHit::kLowBandwidth, ThresholdHit::kLowThreshold, ThresholdHit::kLowRatio, ThresholdHit::kLowLevel,
		  ThresholdHit::kLowDownRatio, ThresholdHit::kLowUpRatio },
		{ ThresholdHit::kMidBandwidth, ThresholdHit::kMidThreshold, ThresholdHit::kMidRatio, ThresholdHit::kMidLevel,
		  ThresholdHit::kMidDownRatio, ThresholdHit::kMidUpRatio },
		{ ThresholdHit::kHighBandwidth, ThresholdHit::kHighThreshold, ThresholdHit::kHighRatio, ThresholdHit::kHighLevel,
		  ThresholdHit::kHighDownRatio, ThresholdHit::kHighUpRatio },
	};
	return kTable[std::min<size_t>(band, 2)][std::min<size_t>(static_cast<size_t>(handle), 5)];
}

OwlttGraph::Handle OwlttGraph::handleOfHit(ThresholdHit hit) const {
	for (size_t band = 0; band < 3; ++band) {
		for (const Handle h : { Handle::BandwidthBar, Handle::ThresholdBar, Handle::RatioStrip, Handle::LevelStrip,
		                        Handle::DownRatio, Handle::UpRatio }) {
			if (hitFor(band, h) == hit) {
				return h;
			}
		}
	}
	return Handle::ThresholdBar;
}

bool OwlttGraph::isRatioTrimHit(ThresholdHit hit) const {
	const Handle h = handleOfHit(hit);
	return (h == Handle::DownRatio || h == Handle::UpRatio) && hit != ThresholdHit::kNone;
}

visage::Point OwlttGraph::centreOfHit(ThresholdHit hit) const {
	if (hit == ThresholdHit::kLowCrossover) {
		return crossoverHandle(0);
	}
	if (hit == ThresholdHit::kHighCrossover) {
		return crossoverHandle(1);
	}
	return ringCentre(bandForHit(hit), handleOfHit(hit));
}

/// **THE MODULATION ROAD OF A HANDLE**: the crossovers, every bar and thumb and both strips are `ModHandle`s.
ModHandle* OwlttGraph::modForHit(ThresholdHit hit) const {
	if (hit == ThresholdHit::kLowCrossover) {
		return &crossoverMod(0);
	}
	if (hit == ThresholdHit::kHighCrossover) {
		return &crossoverMod(1);
	}
	if (hit == ThresholdHit::kNone) {
		return nullptr;
	}
	return &bandMod(bandForHit(hit), handleOfHit(hit));
}

OwlttGraph::Track OwlttGraph::ratioTrack(size_t band) const {
	const visage::Bounds xover = barArea();
	const float x0 = band == 0 ? xover.x() : bandEdge(band - 1);
	const float x1 = band == 2 ? xover.right() : bandEdge(band);
	const TrackSpan span = ratioTrackOf(x0, x1);
	return { span.x0, span.x1 };
}

/// **EACH BAND HANDLE'S MODULATION, mapped through the same picture the handle is drawn from**: one vertical axis for a
/// bar (the value's height, folded through the global shift and, for the bandwidth, the threshold it hangs from), one
/// horizontal axis for a thumb (the direction's ratio along the track).
ModHandle& OwlttGraph::bandMod(size_t band, Handle handle) const {
	if (!bandModBuilt_) {
		for (size_t b = 0; b < 3; ++b) {
			const auto yOfThreshold = [this](double v) {
				const float eff = std::clamp(static_cast<float>(v) + shiftFor(Handle::ThresholdBar), 0.0f, 1.0f);
				return thresholdToY(eff, barArea());
			};
			const auto yOfBandwidth = [this, b](double v) {
				// THE UP BAR HANGS FROM THE DOWN THRESHOLD AS MODULATION HAS LEFT IT: the engine derives the up threshold from the two, so a
				// route on the threshold moves this bar too and its stroke and dot are measured under the modulated threshold.
				const float thr = std::clamp(static_cast<float>(control(kBandParams[b].threshold).normalizedModulated())
				                                 + shiftFor(Handle::ThresholdBar),
				                             0.0f, 1.0f);
				const float bw = std::clamp(static_cast<float>(v) + shiftFor(Handle::BandwidthBar), 0.0f, 1.0f);
				return thresholdToY(barValuesOf(thr, bw).up, barArea());
			};
			const auto xOfDown = [this, b](double v) {
				const owltt::EffectiveBand e = effective(b);
				const Track t = ratioTrack(b);
				const float r = std::clamp(e.ratio + static_cast<float>(v) - 0.5f, 0.0f, 1.0f);
				return t.x0 + r * (t.x1 - t.x0);
			};
			// THE STRIPS TOO: a vertical axis over the effective value's height, the ratio through the global ratio's shift.
			const auto yOfRatio = [this](double v) {
				const float eff = std::clamp(static_cast<float>(v) + shiftFor(Handle::RatioStrip), 0.0f, 1.0f);
				return barArea().bottom() - eff * barArea().height();
			};
			const auto yOfLevel = [this](double v) {
				return barArea().bottom() - std::clamp(static_cast<float>(v), 0.0f, 1.0f) * barArea().height();
			};
			bandMod_[b * 6 + 4] = ModHandle({ ModHandleAxis { &control(kBandParams[b].ratio), false, yOfRatio } });
			bandMod_[b * 6 + 5] = ModHandle({ ModHandleAxis { &control(kBandParams[b].level), false, yOfLevel } });
			bandMod_[b * 6 + 0] = ModHandle({ ModHandleAxis { &control(kBandParams[b].threshold), false, yOfThreshold } });
			bandMod_[b * 6 + 1] = ModHandle({ ModHandleAxis { &control(kBandParams[b].bandwidth), false, yOfBandwidth } });
			bandMod_[b * 6 + 2] = ModHandle({ ModHandleAxis { &control(kBandParams[b].downRatio), true, xOfDown } });
			bandMod_[b * 6 + 3] = ModHandle({ ModHandleAxis { &control(kBandParams[b].upRatio), true, xOfDown } });
		}
		bandModBuilt_ = true;
	}
	size_t kind = 0;
	switch (handle) {
	case Handle::ThresholdBar: kind = 0; break;
	case Handle::BandwidthBar: kind = 1; break;
	case Handle::DownRatio: kind = 2; break;
	case Handle::UpRatio: kind = 3; break;
	case Handle::RatioStrip: kind = 4; break;
	case Handle::LevelStrip: kind = 5; break;
	}
	return bandMod_[std::min<size_t>(band, 2) * 6 + kind];
}

OwlttGraph::HandleLook OwlttGraph::lookOf(size_t band, Handle handle) const {
	// THE CONTROL'S OWN ANSWER, the same `ModDisplay` a knob draws from — `routable` is the gate and the
	// glow asked once (armed, may reach here), `amount` the armed source's route, `bipolar` what that
	// source is publishing now. Nothing here is computed from the mod state directly, because the
	// control's seating is where a fact about the control's modulation is described.
	const device::ModDisplay shown = controlForHit(hitFor(band, handle)).display();
	HandleLook look;
	look.lit = shown.routable;
	look.amount = shown.armed && shown.isDestination ? shown.amount : 0.0f;
	look.bipolar = shown.bipolar;
	return look;
}


double OwlttGraph::noteHz() const {
	constexpr size_t kNoteHz = 17; // `Owltt::kReadingCount - 1`: the note Key Track places the crossovers on, or 0
	return host_.readingCountAt(device_) > kNoteHz ? static_cast<double>(host_.readingAt(device_, kNoteHz)) : 0.0;
}

double OwlttGraph::cornerHz(size_t band) const {
	// THE CORNER THE DEVICE RUNS AT: the knob, or — Key Track with a note — the note moved by its offset.
	const auto param = band == 0 ? owltt::Param::LowCrossover : owltt::Param::HighCrossover;
	const double note = noteHz();
	return owltt::trackedCrossoverHz(control(static_cast<size_t>(param)).value(), note > 0.0, note);
}

float OwlttGraph::bandEdge(size_t band) const {
	if (combMode()) {
		// FIXED THIRDS: a harmonic class has no frequency range to draw (`combMode`).
		const visage::Bounds box = plot();
		return box.x() + box.width() * static_cast<float>(band + 1) / 3.0f;
	}
	// THE LINE AT THE SET VALUE, whatever note plays; where the note puts the split is the ghost.
	const auto param = band == 0 ? owltt::Param::LowCrossover : owltt::Param::HighCrossover;
	return hzToX(static_cast<float>(control(static_cast<size_t>(param)).value()), plot());
}

std::optional<float> OwlttGraph::ghostX(size_t band) const {
	if (combMode() || !(noteHz() > 0.0)) {
		return std::nullopt; // the comb's lanes are knob scales: nothing on them moves with a note
	}
	return hzToX(static_cast<float>(cornerHz(band)), plot());
}

bool OwlttGraph::combMode() const {
	return owltt::isCombMode(std::lround(host_.fieldAt(device_, static_cast<size_t>(owltt::Param::Mode))));
}

float OwlttGraph::combLaneX(double knob, bool high) const {
	// BOTH HANDLES ON ONE LOG SCALE OF TOOTH SPACING (20 Hz .. 4 kHz: Low's knob is its spacing, High's a fifth of its knob), a ring radius in from each end so
	// they stay grabbable. The default pair (200 and 400 Hz) is an octave apart, never on top of each other. A scale of spacings, not of band edges: the
	// plot's columns are fixed thirds.
	const visage::Bounds box = plot();
	const float inset = OwlttGraph::kRingRadius;
	const double t = std::clamp(std::log2(std::max(owltt::combSpacingHz(knob, high), 1.0) / 20.0) / std::log2(200.0), 0.0, 1.0);
	return box.x() + inset + static_cast<float>(t) * std::max(0.0f, box.width() - 2.0f * inset);
}

double OwlttGraph::combLaneKnob(float x, bool high) const {
	const visage::Bounds box = plot();
	const float inset = OwlttGraph::kRingRadius;
	const float span = std::max(1.0f, box.width() - 2.0f * inset);
	const double t = std::clamp(static_cast<double>((x - box.x() - inset) / span), 0.0, 1.0);
	const double spacing = 20.0 * std::pow(200.0, t);
	return high ? spacing * (owltt::kCombHighUnityKnob / owltt::kCombLowUnityKnob) : spacing;
}

std::vector<float> OwlttGraph::combCurve(size_t band, size_t points) const {
	std::vector<float> out(points, 0.0f);
	const double s1 = owltt::combSpacingHz(control(static_cast<size_t>(owltt::Param::LowCrossover)).value(), false);
	const double s2 = owltt::combSpacingHz(control(static_cast<size_t>(owltt::Param::HighCrossover)).value(), true);
	const long mode = std::lround(host_.fieldAt(device_, static_cast<size_t>(owltt::Param::Mode)));
	const int stages = mode == owltt::kCombSharpMode ? 2 : 1;
	const auto g = static_cast<float>(control(static_cast<size_t>(owltt::Param::ResHome)).value() * owltt::kCombMaxResonance);
	for (size_t i = 0; i < points; ++i) {
		const double u = kCombCurveSpan * static_cast<double>(i) / static_cast<double>(std::max<size_t>(points - 1, 1));
		out[i] = owltt::combResponse(u, s2 / std::max(s1, 1.0e-9), stages, g, g)[std::min<size_t>(band, 2)];
	}
	return out;
}

uint32_t OwlttGraph::combBandColour(size_t band) noexcept {
	constexpr uint32_t kColours[3] = { 0xff3FCB8F, 0xffC9D64A, 0xffD65FB6 };
	return kColours[std::min<size_t>(band, 2)];
}

float OwlttGraph::combCurveX(double harmonic) const {
	const visage::Bounds area = barArea();
	return area.x() + area.width() * static_cast<float>(harmonic / kCombCurveSpan);
}

std::vector<OwlttGraph::CombLayer> OwlttGraph::combLayers(size_t points) const {
	std::vector<CombLayer> out;
	if (!combMode()) {
		return out;
	}
	const visage::Bounds area = barArea();
	const float yBase = area.bottom() - kCombBottomPad;
	const float span = area.height() - kCombTopMargin - kCombBottomPad;
	for (size_t b = 0; b < 3; ++b) {
		CombLayer layer;
		layer.band = b;
		layer.colour = combBandColour(b);
		layer.x0 = area.x();
		layer.x1 = area.right();
		const std::vector<float> curve = combCurve(b, points);
		layer.y.reserve(curve.size());
		for (const float v : curve) {
			layer.y.push_back(yBase - std::clamp(v, 0.0f, 1.0f) * span);
		}
		out.push_back(std::move(layer));
	}
	return out;
}

void OwlttGraph::setCrossoversDraggable(bool on) {
	rail_ = on;
	redraw();
}

visage::Bounds OwlttGraph::rail() const {
	if (!rail_) {
		return {};
	}
	const visage::Bounds box = plot();
	return { box.x(), box.y(), box.width(), kRailHeight };
}

/// THE COMBINED-REDUCTION READOUT: in the window it takes the lane's right end, which nothing else uses at that height (the strip
/// headers are in the bars' area below it); on the card, which has no lane, the bars' area's top right. (The master clip light that
/// used to sit beside it is on the output level meter now.)
visage::Bounds OwlttGraph::readoutBounds() const {
	const visage::Bounds lane = rail();
	const float y = lane.width() > 0.0f ? lane.y() + (lane.height() - 12.0f) * 0.5f : barArea().y() + 2.0f;
	const float right = lane.width() > 0.0f ? lane.right() : barArea().right();
	return { right - 6.0f - 52.0f, y, 52.0f, 12.0f };
}

visage::Bounds OwlttGraph::stripHeader(size_t band, size_t which) const {
	const visage::Bounds xover = barArea();
	const float x0 = band == 0 ? xover.x() : bandEdge(band - 1);
	const float x1 = band == 2 ? xover.right() : bandEdge(band);
	const StripSpan strip = stripSpanOf(x0, x1);
	const float a = which == 0 ? strip.x0 : strip.mid;
	const float b = which == 0 ? strip.mid : strip.x1;
	return { a - 4.0f, xover.y() + 2.0f, b - a + 8.0f, 10.0f };
}

visage::Bounds OwlttGraph::barArea() const {
	const visage::Bounds box = plot();
	const float lane = rail_ ? kRailHeight : 0.0f;
	const float table = editor_ ? kTableHeight : 0.0f;
	// THE BARS ARE CONFINED BELOW THE LANE AND ABOVE THE TABLE, not merely outranked by them: a grip pushed into either
	// became unreachable at the end of its travel, which is where a hand goes to bring it back.
	return { box.x(), box.y() + lane, box.width(), std::max(0.0f, box.height() - lane - table) };
}

visage::Bounds OwlttGraph::tableArea() const {
	if (!editor_) {
		return {};
	}
	const visage::Bounds box = plot();
	return { box.x(), box.bottom() - kTableHeight, box.width(), kTableHeight };
}

fx::owltt::Param OwlttGraph::tableParam(size_t row, size_t band) {
	using P = owltt::Param;
	static constexpr P kTable[kTableRows][3] = {
		{ P::LowInput, P::MidInput, P::HighInput },
		{ P::LowLevel, P::MidLevel, P::HighLevel },
		{ P::LowRatio, P::MidRatio, P::HighRatio }, // the read-out row: never bound to a box
		{ P::LowWidth, P::MidWidth, P::HighWidth },
		{ P::LowAttack, P::MidAttack, P::HighAttack },
		{ P::LowRelease, P::MidRelease, P::HighRelease },
	};
	return kTable[std::min(row, kTableRows - 1)][std::min<size_t>(band, 2)];
}

const char* OwlttGraph::tableCaption(size_t row) {
	static constexpr const char* kCaptions[kTableRows] = { "IN", "OUT", "RATIO", "WIDTH", "ATK", "REL" };
	return kCaptions[std::min(row, kTableRows - 1)];
}

std::string OwlttGraph::ratioReadoutText(size_t band) const {
	const Meters m = meters();
	const size_t b = std::min<size_t>(band, 2);
	// DOWN FIRST, THEN UP: a down arrow for the downward compressor (acts above the threshold), an up arrow for the upward one (acts below the bandwidth bar).
	return "\xE2\x86\x93" + owltt::ratioText(m.ratios[b]) + " \xE2\x86\x91" + owltt::ratioText(m.ratios[3 + b]);
}

visage::Bounds OwlttGraph::tableCell(size_t row, size_t band) const {
	// THE COLUMNS ARE THE BANDS: a cell is centred in its band's span (the first band's starts after the captions' gutter) and
	// a narrow band narrows its cell down to a floor; cells never overlap - one that would is pushed right of the last.
	const visage::Bounds t = tableArea();
	const float lows[3] = { t.x() + kTableGutter, bandEdge(0), bandEdge(1) };
	const float highs[3] = { bandEdge(0), bandEdge(1), t.right() };
	constexpr float kCellMax = 96.0f;
	constexpr float kCellMin = 46.0f;
	constexpr float kCellGap = 4.0f;
	float previousRight = t.x() + kTableGutter - kCellGap;
	visage::Bounds out {};
	for (size_t b = 0; b <= std::min<size_t>(band, 2); ++b) {
		const float span = std::max(0.0f, highs[b] - lows[b]);
		const float w = std::clamp(span - 8.0f, kCellMin, kCellMax);
		float x = lows[b] + (span - w) * 0.5f;
		x = std::max(x, previousRight + kCellGap);
		x = std::min(x, std::max(previousRight + kCellGap, t.right() - 2.0f - w));
		out = { x, t.y() + kTablePad + static_cast<float>(row) * kTableRowHeight, w, kTableRowHeight - 2.0f };
		previousRight = x + w;
	}
	return out;
}

void OwlttGraph::layoutTable() {
	if (!editor_) {
		return;
	}
	for (size_t row = 0; row < kTableRows; ++row) {
		for (size_t band = 0; band < 3; ++band) {
			if (cells_[row][band] != nullptr) {
				const visage::Bounds c = tableCell(row, band);
				cells_[row][band]->setBounds(c.x(), c.y(), c.width(), c.height());
			}
		}
	}
	tableEdges_ = { bandEdge(0), bandEdge(1) };
}

void OwlttGraph::resized() {
	layoutTable();
}

void OwlttGraph::setEditor(bool on) {
	if (editor_ == on) {
		return;
	}
	editor_ = on;
	rail_ = on || rail_;
	if (on) {
		for (size_t row = 0; row < kTableRows; ++row) {
			if (row == kRatioRow) {
				continue; // a read-out, drawn in `draw`
			}
			for (size_t band = 0; band < 3; ++band) {
				DeviceControl* ctrl = &control(static_cast<size_t>(tableParam(row, band)));
				auto box = std::make_unique<ValueBox>(*ctrl, "");
				box->setCompact(true);
				if (row == 1) {
					// THE FACE READS ONE-DECIMAL dB (the device's own text); TYPE-IN OPENS ON dB AT FULL PRECISION, so what is typed reads back through
					// the inverse gain law to the exact stored value.
					ctrl->setEditTextFormatter([](double v) { return owltt::bandLevelEditText(v); });
				}
				if (row >= 4 || row == 1) {
					// THE OFFSETS, AND OUT'S dB, READ SIGNED FROM THEIR CENTRE through the device's own words (`kTextOps`): the box prints the
					// declared unit unless it is told otherwise.
					box->setReadoutFormatter([ctrl](double v) { return ctrl->textAt(v); });
				}
				addChild(box.get());
				cells_[row][band] = std::move(box);
			}
		}
		layoutTable();
	}
	redraw();
}

ModHandle& OwlttGraph::crossoverMod(size_t which) const {
	if (!crossoverModBuilt_) {
		for (size_t i = 0; i < 2; ++i) {
			const auto param = i == 0 ? owltt::Param::LowCrossover : owltt::Param::HighCrossover;
			// A CONTROL VALUE TO AN X: the same road `bandEdge` draws the line by — the set value on the plot's
			// frequency axis. No second formula.
			crossoverMod_[i] = ModHandle({ ModHandleAxis {
			    &control(static_cast<size_t>(param)), true, [this, i](double value) {
				    if (combMode()) {
					    return combLaneX(value, i == 1);
				    }
				    return hzToX(static_cast<float>(value), plot());
			    } } });
		}
		crossoverModBuilt_ = true;
	}
	return crossoverMod_[which];
}

visage::Point OwlttGraph::crossoverHandle(size_t which) const {
	const visage::Bounds r = rail();
	if (r.width() <= 0.0f) {
		return {};
	}
	// ON THE LINE IT MOVES, at the lane's midline. A handle ON the thing beats a handle NEAR it, and
	// held a radius inside the plot so the ends of the sweep stay grabbable.
	if (combMode()) {
		// EACH HANDLE ON ITS KNOB'S OWN SCALE (the columns do not move with it).
		return { combLaneX(control(static_cast<size_t>(which == 0 ? owltt::Param::LowCrossover : owltt::Param::HighCrossover)).value(), which == 1), r.y() + r.height() * 0.5f };
	}
	const float x = std::clamp(bandEdge(which), r.x() + OwlttGraph::kRingRadius, r.right() - OwlttGraph::kRingRadius);
	return { x, r.y() + r.height() * 0.5f };
}

bool OwlttGraph::isBandwidthHit(ThresholdHit hit) const {
	return hit == ThresholdHit::kLowBandwidth || hit == ThresholdHit::kMidBandwidth ||
	       hit == ThresholdHit::kHighBandwidth;
}

bool OwlttGraph::isThresholdHit(ThresholdHit hit) const {
	return hit == ThresholdHit::kLowThreshold || hit == ThresholdHit::kMidThreshold || hit == ThresholdHit::kHighThreshold;
}

OwlttGraph::ThresholdHit OwlttGraph::hitTestThreshold(visage::Point pos) const {
	const visage::Bounds xover = barArea();
	const visage::Bounds whole = plot();
	// THE TABLE IS NOT THE PLOT'S: its boxes are children and take their own presses.
	if (!whole.contains(pos) || (editor_ && tableArea().contains(pos))) {
		return ThresholdHit::kNone;
	}

	// THE LANE FIRST, AND IT OWNS ITS BAND OUTRIGHT. Nothing else is drawn in it, so there is no ordering question of
	// the kind that has cost this file three bugs: the bars are simply not in this rectangle.
	const visage::Bounds r = rail();
	if (r.width() > 0.0f && r.contains(pos)) {
		constexpr float kGrab = 10.0f;
		// THE NEARER OF THE TWO, within a grab radius (`ModHandle::nearest`).
		const std::array<visage::Point, 2> centres { crossoverHandle(0), crossoverHandle(1) };
		const size_t taken = ModHandle::nearest(centres, pos, kGrab);
		if (taken != ModHandle::npos) {
			return taken == 0 ? ThresholdHit::kLowCrossover : ThresholdHit::kHighCrossover;
		}
		return ThresholdHit::kNone;
	}

	const float xLow = bandEdge(0);
	const float xHigh = bandEdge(1);

	constexpr float kBarHitHeight = 8.0f;

	struct BandRegion {
		float x0, x1;
		ThresholdHit bandwidth, threshold, ratio, level, down, up;
	};
	const std::array<BandRegion, 3> regions = {
	    BandRegion { xover.x(), xLow, ThresholdHit::kLowBandwidth, ThresholdHit::kLowThreshold, ThresholdHit::kLowRatio,
	                 ThresholdHit::kLowLevel, ThresholdHit::kLowDownRatio, ThresholdHit::kLowUpRatio },
	    BandRegion { xLow, xHigh, ThresholdHit::kMidBandwidth, ThresholdHit::kMidThreshold, ThresholdHit::kMidRatio,
	                 ThresholdHit::kMidLevel, ThresholdHit::kMidDownRatio, ThresholdHit::kMidUpRatio },
	    BandRegion { xHigh, xover.right(), ThresholdHit::kHighBandwidth, ThresholdHit::kHighThreshold,
	                 ThresholdHit::kHighRatio, ThresholdHit::kHighLevel, ThresholdHit::kHighDownRatio,
	                 ThresholdHit::kHighUpRatio },
	};

	for (const auto& region : regions) {
		if (pos.x < region.x0 || pos.x > region.x1) {
			continue;
		}

		// THE STRIPS ARE ASKED FIRST: they are the narrow control and cannot afford a hole cut across them by a bar. (The
		// rule this file paid for twice - overlapping grab regions cannot be ordered away, one is always unreachable
		// somewhere, so the order says which can afford the loss.)
		const StripSpan strip = stripSpanOf(region.x0, region.x1);
		if (pos.x >= strip.x0 && pos.x <= strip.x1) {
			return pos.x < strip.mid ? region.ratio : region.level;
		}

		const size_t band = bandForHit(region.threshold);

		// THE THUMBS NEXT (the window only): small and sitting just off their bars, they win over the bar's wide band
		// where they overlap it.
		if (editor_) {
			constexpr float kThumbGrab = 8.0f;
			const std::array<visage::Point, 2> thumbs { ringCentre(band, Handle::DownRatio),
				                                        ringCentre(band, Handle::UpRatio) };
			const size_t taken = ModHandle::nearest(thumbs, pos, kThumbGrab);
			if (taken != ModHandle::npos) {
				return taken == 0 ? region.down : region.up;
			}
		}

		const BarYs ys = barYs(band);
		const RingPair rings = ringXsOf(region.x0, region.x1);
		const bool nearThreshold = std::abs(pos.y - ys.threshold) < kBarHitHeight;
		const bool nearBandwidth = std::abs(pos.y - ys.bandwidth) < kBarHitHeight;

		if (nearThreshold && !nearBandwidth) {
			return region.threshold;
		}
		if (nearBandwidth && !nearThreshold) {
			return region.bandwidth;
		}
		if (nearThreshold && nearBandwidth) {
			// THE BARS OVERLAP (a gap of zero, or a threshold at the floor): the left half takes the threshold and the right
			// the bandwidth, which is where their rings sit.
			return pos.x < (rings.threshold + rings.bandwidth) * 0.5f ? region.threshold : region.bandwidth;
		}
	}

	return ThresholdHit::kNone;
}


OwlttGraph::Meters OwlttGraph::meters() const {
	Meters m;
	if (host_.readingCountAt(device_) < 10) {
		return m;
	}
	for (size_t i = 0; i < 3; ++i) {
		m.grDB[i] = host_.readingAt(device_, i);
		m.inputLevelDB[i] = host_.readingAt(device_, 3 + i);
		m.outputLevelDB[i] = host_.readingAt(device_, 6 + i);
	}
	// THE EXTRAS (backlog EL), only when the publisher sent them — a device that publishes the old ten
	// leaves the lights off and the readout at zero rather than reading past its count.
	if (host_.readingCountAt(device_) >= 14) {
		for (size_t i = 0; i < 3; ++i) {
			m.bandSaturating[i] = host_.readingAt(device_, 10 + i) != 0.0f;
		}
		m.combinedGrDb = host_.readingAt(device_, 13);
	}
	// THE EFFECTIVE RATIOS (readings 20..25), when the publisher sends them; 1:1 otherwise.
	if (host_.readingCountAt(device_) >= 26) {
		for (size_t i = 0; i < 6; ++i) {
			const float r = host_.readingAt(device_, 20 + i);
			m.ratios[i] = r >= 1.0f ? r : 1.0f;
		}
	}
	// EACH BAND'S SECOND CHANNEL (backlog LQ), or the first again from a publisher with one linked gain.
	m.grSecond = m.grDB;
	if (host_.readingCountAt(device_) >= 17) {
		for (size_t i = 0; i < 3; ++i) {
			m.grSecond[i] = host_.readingAt(device_, 14 + i);
		}
	}
	return m;
}

bool OwlttGraph::update() {
	// THE TABLE FOLLOWS THE CROSSOVERS: its columns are the bands, which move with a drag or a route.
	if (editor_ && (bandEdge(0) != tableEdges_[0] || bandEdge(1) != tableEdges_[1])) {
		layoutTable();
		redraw();
	}
	// A ROUTED SOURCE THAT MOVES A HANDLE'S CONTROL REPAINTS THE PLOT (its live dot is drawn from that value); a plot with nothing
	// routed reads the same numbers every tick and repaints nothing.
	const bool modulationMovedNow = modulationMoved();
	// THE GHOSTS AND THE READOUTS FOLLOW THE NOTE.
	if (const double note = noteHz(); note != drawnNote_) {
		drawnNote_ = note;
		redraw();
	}
	const Meters now = meters();
	// FIELD BY FIELD. A memcmp would be tempting and wrong: the struct
	// has padding after the bool, and padding is not required to hold any particular value.
	const bool moved = now.grDB != drawnMeters_.grDB || now.inputLevelDB != drawnMeters_.inputLevelDB
	                   || now.outputLevelDB != drawnMeters_.outputLevelDB
	                   || now.bandSaturating != drawnMeters_.bandSaturating
	                   || now.combinedGrDb != drawnMeters_.combinedGrDb || now.grSecond != drawnMeters_.grSecond
	                   || now.ratios != drawnMeters_.ratios;
	if (!moved && !modulationMovedNow) {
		return false;
	}
	drawnMeters_ = now;
	redraw();
	return true;
}

void OwlttGraph::draw(visage::Canvas& canvas) {
	refreshWatch(); // a state installed after the last layout is found here

	// THE BARS, STRIPS AND METERS ARE DRAWN IN `barArea()`, WHICH IS WHAT THE HIT TEST USES. With the
	// crossover lane on, that is the plot minus the lane at the top; with it off the two are the same
	// rectangle. Naming the local `xover` keeps the block below unchanged — and the point is that
	// there is ONE answer to "where does a bar go", not that the name is pretty.
	const visage::Bounds xover = barArea();
	// THE PLOT'S FRAME AND ITS TWO CROSSOVER LINES, which the card used to draw around this block.
	// They belong to the picture rather than to whatever holds it.
	const visage::Bounds whole = plot();
	canvas.setColor(withAlpha(kSurface, 0.45f));
	canvas.roundedRectangle(whole.x(), whole.y(), whole.width(), whole.height(), 5.0f);
	canvas.setColor(withAlpha(kLine, 0.6f));
	canvas.roundedRectangleBorder(whole.x(), whole.y(), whole.width(), whole.height(), 5.0f, 1.0f);

	const float xLow = bandEdge(0);
	const float xHigh = bandEdge(1);
	canvas.setColor(withAlpha(kLine, 0.8f));
	canvas.segment(xLow, whole.y(), xLow, whole.bottom(), 1.0f, true);
	canvas.segment(xHigh, whole.y(), xHigh, whole.bottom(), 1.0f, true);
	for (size_t band = 0; band < 2; ++band) {
		if (const std::optional<float> ghost = ghostX(band); ghost.has_value()) {
			// The window has room to say where in Hz; the card draws the line alone.
			drawKeyGhost(canvas, *ghost, xover.y(), xover.bottom(), rail().width() > 0.0f ? frequencyText(static_cast<float>(cornerHz(band))) : std::string(),
			             xover.y() + 2.0f + static_cast<float>(band) * 12.0f, whole.right());
		}
	}
	// IN COMB: THE THREE BANDS' RESPONSE CURVES, OVERLAID ACROSS THE FULL PLOT behind every column's strips and handles, one colour per band (`combLayers`).
	// Faint guides at the harmonics first, so the teeth read against them; then a translucent fill and a line per band, so where two cross both stay visible.
	if (combMode()) {
		for (int k = 0; k <= static_cast<int>(kCombCurveSpan); ++k) {
			const float gx = combCurveX(static_cast<double>(k));
			canvas.setColor(withAlpha(kMuted, k == 1 ? 0.30f : 0.12f));
			canvas.rectangle(std::min(gx, xover.right() - 1.0f), xover.y(), 1.0f, xover.height());
		}
		// FOUR SAMPLES A PIXEL, so a sharp tooth is not stepped over.
		const auto points = static_cast<size_t>(std::max(2.0f, xover.width())) * 4;
		const float yBase = xover.bottom() - kCombBottomPad;
		for (const CombLayer& layer : combLayers(points)) {
			const float w = layer.x1 - layer.x0;
			float prevX = layer.x0;
			float prevY = layer.y.front();
			for (size_t i = 0; i < layer.y.size(); ++i) {
				const float x = layer.x0 + w * static_cast<float>(i) / static_cast<float>(layer.y.size() - 1);
				if (i % 4 == 0) {
					float top = layer.y[i];
					for (size_t k = i; k < std::min(i + 4, layer.y.size()); ++k) {
						top = std::min(top, layer.y[k]);
					}
					canvas.setColor(withAlpha(layer.colour, 0.035f));
					canvas.rectangle(x, top, w * 4.0f / static_cast<float>(layer.y.size()) + 0.5f, yBase - top);
				}
				if (i > 0) {
					canvas.setColor(withAlpha(layer.colour, 0.8f));
					canvas.segment(prevX, prevY, x, layer.y[i], 1.2f, true);
				}
				prevX = x;
				prevY = layer.y[i];
			}
		}
	}


	// THE TABLE UNDER THE BARS: a rule above it, the row captions once at the left, and each band's column heading it by
	// the crossover lines already drawn. The boxes are children and paint themselves.
	if (editor_) {
		const visage::Bounds t = tableArea();
		canvas.setColor(withAlpha(kLine, 0.6f));
		canvas.fill(t.x(), t.y(), t.width(), 1.0f);
		canvas.setColor(withAlpha(kMuted, 0.85f));
		for (size_t row = 0; row < kTableRows; ++row) {
			canvas.text(tableCaption(row), font(kKnobLabelSize), visage::Font::kLeft, t.x() + 7.0f,
			            t.y() + kTablePad + static_cast<float>(row) * kTableRowHeight, kTableGutter - 7.0f,
			            kTableRowHeight - 2.0f);
		}
		// THE RATIO ROW'S READ-OUT, centred in each band's column: the ratios the engine applies this block.
		canvas.setColor(withAlpha(kMuted, 0.95f));
		for (size_t band = 0; band < 3; ++band) {
			const visage::Bounds c = tableCell(kRatioRow, band);
			canvas.text(ratioReadoutText(band), font(kKnobReadoutSize), visage::Font::kCenter, c.x() - 8.0f, c.y(), c.width() + 16.0f,
			            c.height());
		}
	}

	// THE CROSSOVER FREQUENCIES, ON THE LINES THEY BELONG TO AND ALWAYS VISIBLE. They were shown
	// nowhere. A multiband compressor is DEFINED by where it splits, and that
	// number was on no surface: the knobs print a bare `%.2f` through `device::Unit::Number` and the
	// lines carried no label at all.
	//
	// INBOARD OF THE LINE, on the side with room, so a label near either edge of the plot stays on the
	// picture rather than being clipped by it.
	// PLACED BY `bottomText`, clear of the channel letters and of each other.

	// THE CROSSOVER LANE AND ITS TWO HANDLES, when this graph offers them. Drawn against the WHOLE
	// plot because the lane is the strip the bars were pushed out of.
	const visage::Bounds r = rail();
	if (r.width() > 0.0f) {
		canvas.setColor(withAlpha(kSurface, 0.7f));
		canvas.rectangle(r.x(), r.y(), r.width(), r.height());
		canvas.setColor(withAlpha(kLine, 0.5f));
		canvas.fill(r.x(), r.bottom() - 1.0f, r.width(), 1.0f);
		for (size_t which = 0; which < 2; ++which) {
			const visage::Point c = crossoverHandle(which);
			// THE HANDLE STAYS AT THE BASE; its halo and amount stroke go under it, the live dot over it.
			crossoverMod(which).drawUnder(canvas, c.x, c.y, OwlttGraph::kRingRadius);
			canvas.setColor(kSurface);
			ringAt(canvas, c.x, c.y, OwlttGraph::kRingRadius);
			canvas.setColor(kAccent);
			ringOutlineAt(canvas, c.x, c.y, OwlttGraph::kRingRadius, 1.5f);
			crossoverMod(which).drawOver(canvas, c.x, c.y, OwlttGraph::kRingRadius);
		}
		if (editor_) {
			// THE COLOUR KEY for the bars and thumbs: orange is the downward compressor, blue the upward.
			float x = r.x() + 8.0f;
			for (const auto& [text, colour] : { std::pair<const char*, uint32_t> { "DOWN", kValue },
				                                 std::pair<const char*, uint32_t> { "UP", kAccent } }) {
				const float w = std::max(14.0f, 6.5f * static_cast<float>(std::strlen(text)));
				canvas.setColor(colour);
				canvas.fill(x, r.y() + 5.0f, 5.0f, 5.0f);
				canvas.setColor(withAlpha(kMuted, 0.9f));
				canvas.text(text, font(kKnobLabelSize), visage::Font::kLeft, x + 8.0f, r.y(), w, r.height());
				x += w + 14.0f;
			}
		}
	}
	// THE CROSSOVER READOUTS, LAST OF THE LANE'S PAINT: drawn before the lane's fill they were veiled by it.
	const BottomText bottom = bottomText();
	for (size_t which = 0; which < 2; ++which) {
		const visage::Bounds label = bottom.frequency[which];
		canvas.setColor(withAlpha(kMuted, 0.85f));
		canvas.text(bottom.frequencyText[which], font(kKnobReadoutSize), visage::Font::kCenter, label.x() - 2.0f,
		            label.y(), label.width() + 4.0f, label.height());
	}
	for (size_t b = 0; b < 3; ++b) {
		const visage::Bounds label = bottom.classLabel[b];
		if (!bottom.classText[b].empty()) {
			canvas.setColor(withAlpha(kSurface, 0.85f));
			canvas.roundedRectangle(label.x() + label.width() * 0.5f - 22.0f, label.y(), 44.0f, label.height(), 3.0f);
			canvas.setColor(withAlpha(kMuted, 0.95f));
			canvas.text(bottom.classText[b], font(kKnobReadoutSize), visage::Font::kCenter, label.x() - 2.0f, label.y(), label.width() + 4.0f,
			            label.height());
		}
	}

	// PER-BAND GRAPH CONTROLS — threshold bars, GR meters, level strips.
	{
		const Meters meters = this->meters();
		const float centerY = xover.y() + xover.height() * 0.5f;

		struct BandRegion { float x0, x1; const float& gr; const float& level; size_t band; };
		const std::array<BandRegion, 3> regions = {
		    BandRegion{xover.x(), xLow, meters.grDB[0], meters.inputLevelDB[0], 0},
		    BandRegion{xLow, xHigh, meters.grDB[1], meters.inputLevelDB[1], 1},
		    BandRegion{xHigh, xover.right(), meters.grDB[2], meters.inputLevelDB[2], 2},
		};

		for (const auto& region : regions) {
			const float regionW = region.x1 - region.x0;
			if (regionW <= 0.0f) continue;

			const size_t b = region.band;
			// IN COMB each column is tinted in its band's colour: its rings and strips (and, below, its curve).
			const bool comb = combMode();
			const uint32_t tint = comb ? combBandColour(b) : 0u;

			// THE VALUES THE DEVICE IS USING, for the strips. The bars come from `barYs` below, which
			// asks this same function -- so the whole band is drawn from one reading.
			const owltt::EffectiveBand eff = effective(b);
			const float ratio = eff.ratio;
			const float level = eff.level;

			// WHERE THE BARS GO — asked, not computed. This block used to read the STORED per-band
			// threshold while `ringCentre` and the hit test read the EFFECTIVE one, so the handles
			// followed the global and the lines under them did not.
			const BarYs ys = barYs(b);
			// THE UPPER LINE IS THE DOWN THRESHOLD (orange): downward compression acts above it. THE LOWER IS THE UP THRESHOLD
			// (blue): upward compression acts below it. Between them the band is left alone.
			const float yDown = ys.threshold;
			const float yUp = ys.bandwidth;

			canvas.setColor(withAlpha(kValue, 0.07f));
			canvas.rectangle(region.x0, xover.y(), regionW, std::max(0.0f, yDown - xover.y()));
			canvas.setColor(withAlpha(kAccent, 0.07f));
			canvas.rectangle(region.x0, yUp, regionW, std::max(0.0f, xover.bottom() - yUp));

			canvas.setColor(kValue);
			canvas.segment(region.x0, yDown, region.x1, yDown, 2.5f, true);
			canvas.setColor(kAccent);
			canvas.segment(region.x0, yUp, region.x1, yUp, 2.5f, true);

			// EVERY HANDLE GOES THROUGH ITS `ModHandle`, which draws the halo, the amount stroke and the live dot.
			const auto modRing = [&](Handle h, uint32_t colour) {
				const visage::Point c = ringCentre(b, h);
				bandMod(b, h).drawUnder(canvas, c.x, c.y, OwlttGraph::kRingRadius);
				canvas.setColor(kSurface);
				ringAt(canvas, c.x, c.y, OwlttGraph::kRingRadius);
				canvas.setColor(colour);
				ringOutlineAt(canvas, c.x, c.y, OwlttGraph::kRingRadius, 1.5f);
				bandMod(b, h).drawOver(canvas, c.x, c.y, OwlttGraph::kRingRadius);
			};
			// THE RATIO THUMBS: a triangle pointing at its bar from outside the band between the bars, sliding along the
			// ratio track. Orange above the threshold bar (the downward ratio), blue below the bandwidth bar (the upward).
			// A ROUTE ON THE THRESHOLD MOVES BOTH BARS (the engine's definition): the threshold ring's own dot says where the top bar is,
			// and where the up bar is under that modulated threshold is drawn here, unless the bandwidth's own dot already says it.
			const auto followDot = [&]() {
				DeviceControl& thr = control(kBandParams[b].threshold);
				if (std::abs(thr.normalizedModulated() - thr.normalized()) <= 1.0e-4) {
					return;
				}
				if (bandMod(b, Handle::BandwidthBar).plan().axes[0].hasDot) {
					return;
				}
				const owltt::EffectiveBand e = effective(b);
				const float modulatedThreshold =
				    std::clamp(static_cast<float>(thr.normalizedModulated()) + shiftFor(Handle::ThresholdBar), 0.0f, 1.0f);
				const visage::Point c = ringCentre(b, Handle::BandwidthBar);
				canvas.setColor(kModulatedDot);
				ringAt(canvas, c.x, thresholdToY(barValuesOf(modulatedThreshold, e.bandwidth).up, barArea()), 3.0f);
			};
			const auto drawThumbs = [&]() {
				const std::array<std::pair<Handle, uint32_t>, 2> thumbs { std::pair { Handle::DownRatio, kValue },
					                                                    std::pair { Handle::UpRatio, kAccent } };
				const Track track = ratioTrack(b);
				canvas.setColor(withAlpha(kLine, 0.7f));
				for (const auto& [h, colour] : thumbs) {
					const visage::Point c = ringCentre(b, h);
					canvas.fill(track.x0, c.y, track.x1 - track.x0, 1.0f);
					(void)colour;
				}
				for (const auto& [h, colour] : thumbs) {
					const visage::Point c = ringCentre(b, h);
					const bool down = h == Handle::DownRatio;
					bandMod(b, h).drawUnder(canvas, c.x, c.y, kThumbHalf);
					const float tip = down ? c.y + 5.0f : c.y - 5.0f;
					const float base = down ? c.y - 4.0f : c.y + 4.0f;
					canvas.setColor(kSurface);
					canvas.triangle(c.x - kThumbHalf - 1.5f, base - (down ? 1.5f : -1.5f), c.x + kThumbHalf + 1.5f,
					                base - (down ? 1.5f : -1.5f), c.x, tip + (down ? 1.5f : -1.5f));
					canvas.setColor(colour);
					canvas.triangle(c.x - kThumbHalf, base, c.x + kThumbHalf, base, c.x, tip);
					bandMod(b, h).drawOver(canvas, c.x, c.y, kThumbHalf);
				}
			};
			if (!editor_) {
				modRing(Handle::ThresholdBar, comb ? tint : kValue);
				modRing(Handle::BandwidthBar, comb ? tint : kAccent);
				followDot();
			}

			// DRAW GR meter — narrowed to central third of band.
			const float grX0 = region.x0 + regionW * 0.33f;
			const float grX1 = region.x0 + regionW * 0.67f;
			const float grW = grX1 - grX0;

			// GR meter background.
			canvas.setColor(withAlpha(kSurface, 0.3f));
			canvas.rectangle(grX0, xover.y(), grW, xover.height());

			// GR meter fill — the DOWN colour for reduction, the UP colour for boost, both opaque (`grFillColour`). **ONE HALF PER CHANNEL
			// (backlog LQ)**: L | R, or M | S in M/S, each with its own gain since the channels came apart. At
			// Link 100% in L/R the halves are the same reading, which is the truth about a linked band.
			const std::array<float, 2> grs { region.gr, meters.grSecond[b] };
			const float halfW = std::max(0.0f, (grW - kMeterSplitGap) * 0.5f);
			for (size_t c = 0; c < 2; ++c) {
				const float x = grX0 + static_cast<float>(c) * (halfW + kMeterSplitGap);
				const float clampedGR = std::clamp(grs[c], -1.0f, 1.0f);
				const float barH = clampedGR * (xover.height() * 0.5f);
				if (barH < 0.0f) {
					canvas.setColor(grFillColour(clampedGR));
					canvas.rectangle(x, centerY, halfW, -barH);
				}
				else if (barH > 0.0f) {
					canvas.setColor(grFillColour(clampedGR));
					canvas.rectangle(x, centerY - barH, halfW, barH);
				}
			}
			// WHICH HALF IS WHICH, under each — "L R" or "M S" from the device's own switch, so the meter
			// cannot call Mid "L". Only when there is room for a letter.
			// The rectangles are `bottomText`'s, which the crossover labels were placed clear of.
			{
				const bool ms = control(static_cast<size_t>(owltt::Param::StereoMode)).value() >= 0.5;
				static constexpr std::array<const char*, 2> kLr { "L", "R" };
				static constexpr std::array<const char*, 2> kMs { "M", "S" };
				canvas.setColor(withAlpha(kMuted, 0.85f));
				size_t c = 0;
				for (size_t i = 0; i < bottom.letters.size(); ++i) {
					if (bottom.letterBand[i] != region.band) {
						continue;
					}
					const visage::Bounds g = bottom.letters[i];
					canvas.text(ms ? kMs[c] : kLr[c], font(kKnobReadoutSize), visage::Font::kCenter, g.x() - 2.0f,
					            g.y(), g.width() + 4.0f, g.height());
					c = std::min<size_t>(c + 1, 1);
				}
			}

			// DRAW input level bar — full height, faint, behind the GR meter.
			// SAME READING COLOUR AS THE GR BAR (kAccent) — both are readouts, not controls.
			// `kValue` is the colour this editor uses for things that ARE values; a meter wearing
			// it reads as a control, which is what misled on the earlier render.
			// IN COMB THE CURVES ARE NOT PER COLUMN: all three are drawn together as a full-width backdrop before this loop (see `combLayers`), so no bar here.
			if (!comb) {
				const float levelH = region.level * xover.height();
				canvas.setColor(withAlpha(kAccent, 0.25f));
				canvas.rectangle(region.x0, xover.bottom() - levelH, regionW, levelH);
			}

			// DRAW ratio and level strips — vertical, over the band.
			const StripSpan strip = stripSpanOf(region.x0, region.x1);
			const float stripX0 = strip.x0;
			const float stripX1 = strip.mid;
			const float stripX2 = strip.x1;

			// Ratio strip (left). THE ACCENT, NOT THE MODULATION COLOUR: this strip wore `kModulation` at
			// rest, so it looked lit whether or not anything was armed — and the real glow on the band
			// level bars could not be found. The modulation colour now means one thing on this picture.
			canvas.setColor(withAlpha(kSurface, 0.3f));
			canvas.rectangle(stripX0, xover.y(), stripX1 - stripX0, xover.height());
			// THE STRIPS ARE NOT BLUE OR ORANGE: those two colours mean upward and downward on this plot (the bars and
			// the thumbs), and the base ratio and the level belong to neither.
			canvas.setColor(withAlpha(comb ? tint : tokens::kGammaAxis, comb ? 0.5f : 0.6f));
			const float ratioH = ratio * xover.height();
			canvas.rectangle(stripX0, xover.bottom() - ratioH, stripX1 - stripX0, ratioH);

			// Level strip (right).
			canvas.setColor(withAlpha(kSurface, 0.3f));
			canvas.rectangle(stripX1, xover.y(), stripX2 - stripX1, xover.height());
			canvas.setColor(withAlpha(comb ? tint : kMuted, comb ? 0.4f : 0.55f));
			const float levelStripH = level * xover.height();
			canvas.rectangle(stripX1, xover.bottom() - levelStripH, stripX2 - stripX1, levelStripH);

			// THE STRIPS' HANDLES: the same ring and `ModHandle` as the bars', drawn in the strip's own colour.
			modRing(Handle::RatioStrip, comb ? tint : tokens::kGammaAxis);
			modRing(Handle::LevelStrip, comb ? tint : kMuted);

			if (editor_) {
				// THE STRIPS' CAPTIONS, once per band, at the top of each strip.
				canvas.setColor(withAlpha(kMuted, 0.9f));
				const visage::Bounds ratioHead = stripHeader(b, 0);
				const visage::Bounds levelHead = stripHeader(b, 1);
				canvas.text("RATIO", font(kKnobLabelSize), visage::Font::kCenter, ratioHead.x(), ratioHead.y(),
				            ratioHead.width(), ratioHead.height());
				canvas.text("LEVEL", font(kKnobLabelSize), visage::Font::kCenter, levelHead.x(), levelHead.y(),
				            levelHead.width(), levelHead.height());
			}

			if (editor_) {
				// THE RING AND THUMB HANDLES LAST, over the meter and the strips, so nothing darkens them.
				modRing(Handle::ThresholdBar, comb ? tint : kValue);
				modRing(Handle::BandwidthBar, comb ? tint : kAccent);
				followDot();
				drawThumbs();
			}

			// Center line.
			canvas.setColor(withAlpha(kLine, 0.4f));
			canvas.segment(grX0, centerY, grX1, centerY, 1.0f, true);
		}

		// EACH BAND'S OWN LIGHT (backlog EL): a square at the top-left of the band's region, while that band's clipper is working.
		// The SUM clipping is the output level meter's light, beside the plot; these say which band is driving it.
		{
			const float dotSize = 6.0f;
			const std::array<float, 3> lefts = { xover.x(), xLow, xHigh };
			for (size_t b = 0; b < 3; ++b) {
				if (meters.bandSaturating[b]) {
					canvas.setColor(kAccent);
					canvas.rectangle(lefts[b] + 4.0f, xover.y() + 4.0f, dotSize, dotSize);
				}
			}
		}
		// AND THE COMBINED GAIN REDUCTION, as a number beside the clip square: the mean |gain change|
		// across the bands, which is what the firmware's front panel showed as its one GR figure. Drawn
		// only when it is a number worth reading — below a tenth of a dB the compressor is idle.
		if (meters.combinedGrDb >= 0.1f) {
			char text[16];
			std::snprintf(text, sizeof(text), "%.1f dB", meters.combinedGrDb);
			const visage::Bounds at = readoutBounds();
			canvas.setColor(kMuted);
			canvas.text(text, font(kKnobReadoutSize), visage::Font::kRight, at.x(), at.y(), at.width(), at.height());
		}
	}

	// THE TOOLTIP, LAST, so nothing paints over it — and drawn BY THIS FRAME rather than handed to
	// the editor's tray.
	//
	// THAT IS THE WHOLE POINT: no coupling to the Feathers plugin, so tooltips still work when the
	// effects are standalone. A graph that asked a `Notifier` to
	// show its text would be a graph that knows the Feathers window exists. This one asks the DEVICE
	// what a point means and draws the answer on itself, so a standalone OWLTT keeps its tooltips by
	// construction rather than by porting anything.
	//
	// `tooltipAt` ALREADY EXISTED AND NOTHING CALLED IT. It shipped with the text and the hit test
	// and no reader, which is the same shape as `travelToValue` next door — a road built and never
	// driven. It was found the only way it can be found: the graph showed no tooltips.
	if (hovering_ && !dragState_.active) {
		if (const char* text = tooltipAt(hover_)) {
			if (text[0] != '\0') {
				const visage::Bounds box = plot();
				constexpr float kW = 190.0f;
				constexpr float kH = 20.0f;
				// FOLLOWS THE POINTER BUT STAYS ON THE PICTURE, and sits ABOVE the cursor so it does
				// not cover the thing being described — a tooltip under the hand is a tooltip over
				// the control.
				const float x = std::clamp(hover_.x - kW * 0.5f, box.x() + 2.0f,
				                           std::max(box.x() + 2.0f, box.right() - kW - 2.0f));
				const float y = hover_.y - kH - 8.0f < box.y() ? hover_.y + 12.0f : hover_.y - kH - 8.0f;
				canvas.setColor(withAlpha(kSurface, 0.96f));
				canvas.roundedRectangle(x, y, kW, kH, 3.0f);
				canvas.setColor(withAlpha(kLine, 0.7f));
				canvas.roundedRectangleBorder(x, y, kW, kH, 3.0f, 1.0f);
				canvas.setColor(kInk);
				// BRIEF OR FULL, as every other control's tooltip — `tooltip.h`.
				canvas.text(displayedTooltip(text), font(kKnobReadoutSize), visage::Font::kCenter, x + 5.0f, y,
				            kW - 10.0f, kH);
			}
		}
	}
}

const char* OwlttGraph::tooltipAt(visage::Point pos) const {
	// ONE HIT TEST, TWO QUESTIONS. `hitTestThreshold` already answers "what is under this point" —
	// use the same enum as the key for tooltips.
	const ThresholdHit hit = hitTestThreshold(pos);
	switch (hit) {
	case ThresholdHit::kNone:
		return nullptr;
	case ThresholdHit::kLowCrossover:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::LowCrossover)].tooltip;
	case ThresholdHit::kHighCrossover:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::HighCrossover)].tooltip;

	// PER-BAND TOOLTIPS — the threshold bars are NOT params, so their text lives here, beside the
	// hit test that resolves them. The strips ARE params (LowRatio, LowLevel, etc.), so their text
	// comes from ParamDesc.
	case ThresholdHit::kLowBandwidth:
	case ThresholdHit::kMidBandwidth:
	case ThresholdHit::kHighBandwidth:
		// THE UPPER BAR IS THRESHOLD + 0.6*BANDWIDTH — it widens the compressed band upward.
		return "Upward compression threshold — quiet signals below this are amplified";
	case ThresholdHit::kLowThreshold:
	case ThresholdHit::kMidThreshold:
	case ThresholdHit::kHighThreshold:
		// THE LOWER BAR IS THE THRESHOLD ITSELF — loud signals above this are compressed.
		return "Downward threshold — dragging it holds the upward threshold still (the bandwidth follows); at the bandwidth's limits it stops or takes it along";
	case ThresholdHit::kLowRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::LowRatio)].tooltip;
	case ThresholdHit::kMidRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::MidRatio)].tooltip;
	case ThresholdHit::kHighRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::HighRatio)].tooltip;
	case ThresholdHit::kLowLevel:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::LowLevel)].tooltip;
	case ThresholdHit::kMidLevel:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::MidLevel)].tooltip;
	case ThresholdHit::kHighLevel:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::HighLevel)].tooltip;
	// THE THUMBS' TEXT IS THEIR PARAMETERS' OWN.
	case ThresholdHit::kLowDownRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::LowDownRatio)].tooltip;
	case ThresholdHit::kMidDownRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::MidDownRatio)].tooltip;
	case ThresholdHit::kHighDownRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::HighDownRatio)].tooltip;
	case ThresholdHit::kLowUpRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::LowUpRatio)].tooltip;
	case ThresholdHit::kMidUpRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::MidUpRatio)].tooltip;
	case ThresholdHit::kHighUpRatio:
		return owltt::kParamDescs[static_cast<size_t>(owltt::Param::HighUpRatio)].tooltip;
	}
	return nullptr;
}

void OwlttGraph::offeredControls(std::vector<Offered>& out) const {
	// THE TWO CROSSOVERS and every band's handles (`kBandControls`' table), dragged: side roads.
	out.push_back({ &control(static_cast<size_t>(owltt::Param::LowCrossover)), Road::Gesture });
	out.push_back({ &control(static_cast<size_t>(owltt::Param::HighCrossover)), Road::Gesture });
	for (const owltt::Param p : { owltt::Param::LowThreshold, owltt::Param::LowBandwidth, owltt::Param::LowRatio,
	                              owltt::Param::LowLevel, owltt::Param::MidThreshold, owltt::Param::MidBandwidth,
	                              owltt::Param::MidRatio, owltt::Param::MidLevel, owltt::Param::HighThreshold,
	                              owltt::Param::HighBandwidth, owltt::Param::HighRatio, owltt::Param::HighLevel }) {
		out.push_back({ &control(static_cast<size_t>(p)), Road::Gesture });
	}
	// THE WINDOW'S THUMBS offer the six ratio trims; the card draws none, so it offers none. (The table's boxes are
	// children and declare themselves.)
	if (editor_) {
		for (const owltt::Param p : { owltt::Param::LowUpRatio, owltt::Param::LowDownRatio, owltt::Param::MidUpRatio,
		                              owltt::Param::MidDownRatio, owltt::Param::HighUpRatio,
		                              owltt::Param::HighDownRatio }) {
			out.push_back({ &control(static_cast<size_t>(p)), Road::Gesture });
		}
	}
}

} // namespace feathers::ui
