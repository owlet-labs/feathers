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

#include "plugin/ui/candle_view.h"

#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include "plugin/ui/celestial.h" // reducedMotionRequested

#include <algorithm>
#include <chrono>
#include <cmath>

namespace feathers::ui {

namespace cdl = fx::candle;

namespace {

constexpr float kTwoPi = 6.2831853f;
constexpr float kPi = 3.14159265f;
/// THE SHORTEST FLAME, Heat 0's: its tip this far above the top ring's back.
constexpr float kLowestFlame = 6.0f;
/// THE POOL's ELLIPSES, as multiples of the candle's radius: the inner edge, the groove the marks ride, the rim.
constexpr std::array<float, 3> kPoolRings { 1.15f, 1.45f, CandleView::kPoolSpread };
/// WHERE A SPLAT LANDS: on the pool at the candle's foot, just outside its wall, as a multiple of its radius.
constexpr float kSplatRing = 1.06f;
/// A SPLAT's BURST: for its first refreshes a ring spreading on the pool.
constexpr int kBurstLife = 14;
/// THE MERIDIANS, six round the candle, turned by `rotation()`; those at the front (sin > 0) bright, the back dim.
constexpr int kMeridianCount = 6;
/// THE RINGS AN OCTAVE: kRings over the axis's octaves.
const float kRingsPerOctave = static_cast<float>(fx::candle::kRings / std::log2(fx::candle::kRingHighHz / fx::candle::kRingLowHz));

/// AN ELLIPSE's ARC from `a0` to `a1` radians, as a polyline (angle 0 at the right, pi/2 at the front); every other piece
/// left out when `dashed`.
void ellipseArc(visage::Canvas& canvas, float cx, float cy, float rx, float ry, float a0, float a1, int steps,
                float thickness, bool dashed) {
	float px = cx + rx * std::cos(a0);
	float py = cy + ry * std::sin(a0);
	for (int i = 1; i <= steps; ++i) {
		const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(steps);
		const float x = cx + rx * std::cos(a);
		const float y = cy + ry * std::sin(a);
		if (!dashed || i % 2 == 1) {
			canvas.segment(px, py, x, y, thickness, true);
		}
		px = x;
		py = y;
	}
}

/// A WIRE DIAMOND centred at (x, y), `r` from its centre to each point.
void wireDiamond(visage::Canvas& canvas, float x, float y, float r, float thickness) {
	canvas.segment(x, y - r, x + r, y, thickness, true);
	canvas.segment(x + r, y, x, y + r, thickness, true);
	canvas.segment(x, y + r, x - r, y, thickness, true);
	canvas.segment(x - r, y, x, y - r, thickness, true);
}

} // namespace

CandleView::CandleView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& heat,
                       device::Modulatable& pool)
    : host_(host), device_(device), controls_ { &heat, &pool } {
	// EACH HANDLE IS A ONE-AXIS `ModHandle` along y.
	mods_[Heat] = ModHandle({ ModHandleAxis { &heat, false, [this](double v) { return heatY(v); } } });
	mods_[Pool] = ModHandle({ ModHandleAxis { &pool, false, [this](double v) { return poolY(v + model_.poolShift); } } });
	reducedMotion_ = reducedMotionRequested();

	onMouseDown() = [this](const visage::MouseEvent& e) {
		const int which = handleAt(e.position);
		if (which < 0) {
			return;
		}
		if (e.repeatClickCount() >= 2) {
			(void)controlOf(which).resetToDefault();
			redraw();
			return;
		}
		ModHandle& mod = mods_[static_cast<size_t>(which)];
		if (e.shouldTriggerPopup() && mod.showMenu(*this)) {
			return;
		}
		dragging_ = which;
		gestureOpen_ = false;
		const visage::Point at = handleCentre(which);
		if (const size_t axis = mod.routeAxisFor(e.isAltDown(), e.position, at.x, at.y); axis != ModHandle::npos) {
			mod.beginRoute(axis, e);
		}
		redraw();
	};
	onMouseDrag() = [this](const visage::MouseEvent& e) {
		if (dragging_ < 0) {
			return;
		}
		ModHandle& mod = mods_[static_cast<size_t>(dragging_)];
		if (mod.routing()) {
			mod.dragRoute(e);
		}
		else {
			if (!gestureOpen_) {
				controlOf(dragging_).beginGesture();
				gestureOpen_ = true;
			}
			controlOf(dragging_).setValue(dragging_ == Heat ? heatOf(e.position.y) : poolOf(e.position.y) - model_.poolShift);
		}
		redraw();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (dragging_ < 0) {
			return;
		}
		if (mods_[static_cast<size_t>(dragging_)].endRoute()) {
			// the route gesture is closed
		}
		else if (gestureOpen_) {
			controlOf(dragging_).endGesture();
			announceControl(*this, controlOf(dragging_));
		}
		gestureOpen_ = false;
		dragging_ = -1;
		redraw();
	};
	const auto hover = [this](const visage::MouseEvent& e) {
		const int under = handleAt(e.position);
		if (!hovering_ || under != hovered_) {
			hovering_ = true;
			hovered_ = under;
			redraw();
		}
	};
	onMouseEnter() = hover;
	onMouseMove() = hover;
	onMouseExit() = [this](const visage::MouseEvent&) {
		hovering_ = false;
		hovered_ = -1;
		redraw();
	};
	installTooltipHover(*this, *this);
}

device::Modulatable& CandleView::controlOf(int handle) const {
	return *controls_[static_cast<size_t>(std::clamp(handle, 0, kHandles - 1))];
}

float CandleView::fieldOf(cdl::Param p) const {
	return host_.fieldAt(device_, static_cast<size_t>(p));
}

//--------------------------------------------------------------------------------------------------//
// GEOMETRY.                                                                                          //
//--------------------------------------------------------------------------------------------------//

visage::Bounds CandleView::plotBounds() const {
	const float inset = 2.0f;
	return { inset, inset, std::max(0.0f, width() - 2.0f * inset), std::max(0.0f, height() - 2.0f * inset) };
}

float CandleView::axisX() const {
	return plotBounds().x() + kAxisWidth;
}

/// THE CANDLE IS CENTRED in the room right of the axis: from a little past it to the Pool handle's furthest reach.
float CandleView::centreX() const {
	const float left = axisX() + 4.0f;
	const float right = std::max(left + 2.0f, plotBounds().right() - kHandleRadius - 2.0f);
	return 0.5f * (left + right);
}

float CandleView::radiusX() const {
	const float half = std::max(1.0f, plotBounds().right() - kHandleRadius - 2.0f - centreX());
	return std::max(1.0f, std::min(half / kPoolSpread, 0.3f * plotBounds().height()));
}

float CandleView::radiusY() const {
	return radiusX() * kTilt;
}

float CandleView::cylinderTop() const {
	const visage::Bounds plot = plotBounds();
	return plot.y() + kFlameShare * plot.height() + radiusY();
}

float CandleView::cylinderBottom() const {
	// ROOM UNDER THE BASE for the pool's widest ellipse's front, where the pool sits when it is off.
	return std::max(cylinderTop() + 1.0f, plotBounds().bottom() - radiusY() * kPoolSpread - 3.0f);
}

float CandleView::yOfHz(double hz) const {
	const double t = std::clamp(std::log(std::max(hz, 1.0e-9) / cdl::kRingLowHz) / std::log(cdl::kRingHighHz / cdl::kRingLowHz),
	                            0.0, 1.0);
	return cylinderBottom() - static_cast<float>(t) * (cylinderBottom() - cylinderTop());
}

double CandleView::hzOf(float y) const {
	const float span = std::max(1.0f, cylinderBottom() - cylinderTop());
	const double t = std::clamp(static_cast<double>((cylinderBottom() - y) / span), 0.0, 1.0);
	return cdl::kRingLowHz * std::pow(cdl::kRingHighHz / cdl::kRingLowHz, t);
}

double CandleView::ringHz(int r) {
	const double t = (static_cast<double>(std::clamp(r, 0, cdl::kRings - 1)) + 0.5) / static_cast<double>(cdl::kRings);
	return cdl::kRingLowHz * std::pow(cdl::kRingHighHz / cdl::kRingLowHz, t);
}

float CandleView::ringY(int r) const {
	return yOfHz(ringHz(r));
}

int CandleView::ringAtY(float y) const {
	const float span = std::max(1.0f, cylinderBottom() - cylinderTop());
	const float t = std::clamp((cylinderBottom() - y) / span, 0.0f, 1.0f);
	return std::clamp(static_cast<int>(t * static_cast<float>(cdl::kRings)), 0, cdl::kRings - 1);
}

uint32_t CandleView::warmAt(float t) {
	// THE HOUSE's WARM TOKENS, low to high: the warm nebula's ridge (deep rose), the ember (orange), the value colour
	// (peach), the warm nebula's pale gold.
	constexpr std::array<uint32_t, 4> kStops { tokens::kNebWarmRidge, tokens::kSeed3, tokens::kValue, tokens::kNebWarmB };
	const float u = std::clamp(t, 0.0f, 1.0f) * static_cast<float>(kStops.size() - 1);
	const size_t i = std::min(static_cast<size_t>(u), kStops.size() - 2);
	return blendColour(kStops[i], kStops[i + 1], u - static_cast<float>(i));
}

uint32_t CandleView::ringColour(int r) {
	return warmAt(static_cast<float>(std::clamp(r, 0, cdl::kRings - 1)) / static_cast<float>(cdl::kRings - 1));
}

int CandleView::stopBandOf(int r) {
	const double hz = ringHz(r);
	int b = 0;
	for (const double split : cdl::kStopSplitHz) {
		b += hz >= split ? 1 : 0;
	}
	return b;
}

float CandleView::heatY(double heat) const {
	const float low = ringY(cdl::kRings - 1) - radiusY() - kLowestFlame;
	const float high = plotBounds().y() + kHandleRadius + 2.0f;
	return low + static_cast<float>(std::clamp(heat, 0.0, 1.0)) * (high - low);
}

double CandleView::heatOf(float y) const {
	const float low = ringY(cdl::kRings - 1) - radiusY() - kLowestFlame;
	const float high = plotBounds().y() + kHandleRadius + 2.0f;
	return std::clamp(static_cast<double>((y - low) / std::min(-1.0f, high - low)), 0.0, 1.0);
}

float CandleView::poolY(double poolLog2) const {
	return yOfHz(std::exp2(std::clamp(poolLog2, cdl::kPoolLog2Min, cdl::kPoolLog2Max)));
}

double CandleView::poolOf(float y) const {
	return std::clamp(std::log2(hzOf(y)), cdl::kPoolLog2Min, cdl::kPoolLog2Max);
}

float CandleView::poolRadiusX() const {
	return radiusX() * kPoolSpread;
}

visage::Point CandleView::handleCentre(int which) const {
	if (which == Heat) {
		return { centreX(), heatY(controlOf(Heat).value()) };
	}
	return { centreX() + poolRadiusX(), poolY(controlOf(Pool).value() + model_.poolShift) };
}

bool CandleView::handleShown(int which) const {
	// EACH HANDLE BY ITS OWN CONTROL's GATE: Heat and Pool are both Freeze and Melt's (in Stop, Stop Time sets the stop).
	const device::ParamDesc& d = controlOf(which).desc();
	return d.gateControl < 0 || device::relevantFor(d, host_.fieldAt(device_, static_cast<size_t>(d.gateControl)));
}

bool CandleView::stopping() const {
	return static_cast<int>(std::lround(fieldOf(cdl::Param::Wick))) == static_cast<int>(cdl::Wick::Stop);
}

int CandleView::handleAt(visage::Point p) const {
	std::array<visage::Point, kHandles> centres {};
	for (int h = 0; h < kHandles; ++h) {
		// A HANDLE NOT DRAWN TAKES NO PRESS: parked far outside, where `nearest` never reaches it.
		centres[static_cast<size_t>(h)] = handleShown(h) ? handleCentre(h) : visage::Point { -1.0e6f, -1.0e6f };
	}
	const size_t at = ModHandle::nearest(centres, p, kHandleRadius);
	return at == ModHandle::npos ? -1 : static_cast<int>(at);
}

std::string CandleView::labelOf(int handle, bool withValue) const {
	const char* name = handle == Heat ? "Heat" : "Pool";
	if (!withValue) {
		return name;
	}
	return std::string(name) + " " + controlOf(handle).text();
}

visage::Point CandleView::markAt(double place) const {
	const bool on = handleShown(Pool) && cdl::poolOn(static_cast<float>(controlOf(Pool).value()));
	const float py = on ? poolY(controlOf(Pool).value() + model_.poolShift) : cylinderBottom();
	const double a = static_cast<double>(kTwoPi) * (place + static_cast<double>(model_.turn));
	return { centreX() + radiusX() * kSplatRing * static_cast<float>(std::cos(a)),
		     py + radiusY() * kSplatRing * static_cast<float>(std::sin(a)) };
}

void CandleView::refreshWatch() {
	ModState* state = routingStateOf(*controls_[0]);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

void CandleView::offeredControls(std::vector<Offered>& out) const {
	for (int h = 0; h < kHandles; ++h) {
		if (handleShown(h)) {
			out.push_back({ controls_[static_cast<size_t>(h)], Road::Gesture });
		}
	}
}

const char* CandleView::tooltipAt(visage::Point local) const {
	const int which = handleAt(local);
	if (which == Heat) {
		return stopping() ? "Heat: the stop's curve — cold an even run-down, hot it hangs on and drops at the last; drag the "
		                    "flame up for hotter"
		                  : "Heat: how fast the wax runs down in pitch — drag the flame up for hotter";
	}
	if (which == Pool) {
		return "Pool: where the drips gather and ring until they fade, on the candle's pitch scale. At the base there is no "
		       "pool";
	}
	if (stopping()) {
		return "The tape stop: each band of the sound with a bar for its speed as it brakes. Stop Time sets how quickly it "
		       "stops";
	}
	return "The candle: your sound's spectrum as wax, low pitches at the base and high ones at the top, each ring as bright "
	       "as that band is loud. Drips run down it, blobs fall, and splats ride round on the turning pool. Drag the flame "
	       "for Heat, the pool's edge for Pool";
}

//--------------------------------------------------------------------------------------------------//
// THE READINGS.                                                                                      //
//--------------------------------------------------------------------------------------------------//

bool CandleView::refresh() {
	refreshWatch(); // a state installed after the card or window bound one is found here
	const size_t count = host_.readingCountAt(device_);
	if (count < static_cast<size_t>(cdl::Reading::kCount)) {
		const bool had = model_.live;
		model_ = {};
		lastSplatSeq_ = -1;
		return had;
	}
	const auto reading = [&](cdl::Reading r, size_t offset = 0) {
		const float v = host_.readingAt(device_, static_cast<size_t>(r) + offset);
		return std::isfinite(v) ? v : 0.0f;
	};
	const Model was = model_;
	model_.live = true;
	model_.flame = std::clamp(reading(cdl::Reading::Flame), -1.0f, 1.0f);
	model_.turn = std::clamp(reading(cdl::Reading::Turn), 0.0f, 1.0f);
	model_.poolShift = std::clamp(reading(cdl::Reading::PoolShift), -12.0f, 12.0f);
	for (size_t r = 0; r < static_cast<size_t>(cdl::kRings); ++r) {
		model_.rings[r] = std::clamp(reading(cdl::Reading::Rings, r), 0.0f, 1.0f);
		model_.running[r] = std::clamp(reading(cdl::Reading::Running, r), 0.0f, 1.0f);
		model_.fall[r] = std::clamp(reading(cdl::Reading::Fall, r), -200.0f, 200.0f);
	}
	for (size_t b = 0; b < static_cast<size_t>(cdl::kStopBands); ++b) {
		model_.stopSpeeds[b] = std::clamp(reading(cdl::Reading::StopSpeeds, b), 0.0f, 1.0f);
	}
	// THE CANDLE TURNS ON WITH THE RECORD, never reset: the turn's step since the last refresh (the shorter way round
	// its wrap) carries the spin on, and the wax fades by kWaxKeep a whole turn of the candle.
	const int frontWas = frontColumn();
	float step = 0.0f;
	if (was.live) {
		float d = model_.turn - was.turn;
		d -= std::round(d);
		step = kTwoPi * kRotationTurns * d;
	}
	if (step != 0.0f) {
		const float keep = std::pow(kWaxKeep, std::fabs(step) / kTwoPi);
		for (auto& ring : model_.wax) {
			for (float& w : ring) {
				w *= keep;
			}
		}
		model_.spin = std::fmod(model_.spin + step, kTwoPi);
		if (model_.spin < 0.0f) {
			model_.spin += kTwoPi;
		}
	}
	// THE WAX WRITES AT THE FRONT: each column the front has come to since the last refresh takes the rings' levels
	// now, and the one it stays on keeps the loudest.
	const bool stop = stopping();
	const auto levelOf = [&](size_t r) {
		const float level = model_.rings[r];
		return stop ? level * (0.3f + 0.7f * model_.stopSpeeds[static_cast<size_t>(stopBandOf(static_cast<int>(r)))]) : level;
	};
	const int front = frontColumn();
	int passed = was.live ? (front - frontWas + kWaxColumns) % kWaxColumns : 0;
	const int dir = step > 0.0f ? -1 : 1; // the spin up brings lower surface angles to the front
	if (dir < 0) {
		passed = (kWaxColumns - passed) % kWaxColumns;
	}
	for (size_t r = 0; r < static_cast<size_t>(cdl::kRings); ++r) {
		const float level = levelOf(r);
		auto& ring = model_.wax[r];
		if (passed == 0) {
			ring[static_cast<size_t>(front)] = std::max(ring[static_cast<size_t>(front)], level);
			continue;
		}
		for (int i = 1; i <= passed; ++i) {
			ring[static_cast<size_t>((frontWas + dir * i + kWaxColumns) % kWaxColumns)] = level;
		}
	}
	model_.smoke = std::clamp(reading(cdl::Reading::Smoke), 0.0f, 1.0f);
	for (size_t b = 0; b < static_cast<size_t>(cdl::kShownBlobs); ++b) {
		const float h = reading(cdl::Reading::Blobs, 2 * b);
		model_.blobs[b] = { h < 0.0f ? -1.0f : std::min(h, 1.0f), std::clamp(reading(cdl::Reading::Blobs, 2 * b + 1), -1.0f, 1.0f) };
	}
	// THE MARKS ON THE POOL, kept here: a droplet lives for tens of milliseconds in the engine, a mark for a turn or so on
	// the picture. Each splat (a new SplatSeq) leaves a mark at every droplet's place, riding round with the turn.
	bool marksAlive = false;
	for (Mark& m : model_.marks) {
		if (m.age < kMarkLife) {
			++m.age;
			marksAlive = true;
		}
	}
	const int splatSeq = static_cast<int>(std::lround(reading(cdl::Reading::SplatSeq)));
	if (lastSplatSeq_ >= 0 && splatSeq != lastSplatSeq_) {
		for (size_t d = 0; d < static_cast<size_t>(cdl::kShownDrops); ++d) {
			const float level = reading(cdl::Reading::Drops, 2 * d + 1);
			if (level < 0.0f) {
				continue;
			}
			const float place = reading(cdl::Reading::Drops, 2 * d);
			model_.marks[nextMark_] = { place - std::floor(place), std::clamp(level, 0.0f, 1.0f), 0 };
			nextMark_ = (nextMark_ + 1) % model_.marks.size();
			marksAlive = true;
		}
	}
	lastSplatSeq_ = splatSeq;
	// THE MOTION, by the clock since the last refresh (held to a tenth of a second, so a stall does not throw drips).
	bool animating = false;
	if (!reducedMotion_) {
		const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		const float dt = lastStep_ < 0.0 ? 0.0f : static_cast<float>(std::clamp(now - lastStep_, 0.0, 0.1));
		lastStep_ = now;
		stepMotion(dt);
		for (const Drip& d : drips_) {
			animating = animating || d.on;
		}
		for (const Wisp& w : wisps_) {
			animating = animating || w.on;
		}
		for (const Ripple& r : ripples_) {
			animating = animating || r.on;
		}
		animating = animating || model_.turn != was.turn;
	}
	const bool moved = model_.flame != was.flame || model_.turn != was.turn || model_.poolShift != was.poolShift || model_.rings != was.rings
	                   || model_.running != was.running || model_.stopSpeeds != was.stopSpeeds;
	bool blobsMoved = false;
	for (size_t b = 0; b < model_.blobs.size(); ++b) {
		blobsMoved = blobsMoved || model_.blobs[b].height != was.blobs[b].height || model_.blobs[b].side != was.blobs[b].side;
	}
	return moved || blobsMoved || marksAlive || animating || !was.live;
}

float CandleView::motionUnit() noexcept {
	motionRng_ ^= motionRng_ << 13;
	motionRng_ ^= motionRng_ >> 17;
	motionRng_ ^= motionRng_ << 5;
	return static_cast<float>(motionRng_ >> 8) / 16777216.0f;
}

float CandleView::rotation() const {
	return reducedMotion_ ? 0.0f : model_.spin;
}

int CandleView::frontColumn() const noexcept {
	const float surface = 0.5f * kPi - model_.spin;
	const float c = surface / kTwoPi * static_cast<float>(kWaxColumns);
	const int i = static_cast<int>(std::lround(c)) % kWaxColumns;
	return i < 0 ? i + kWaxColumns : i;
}

float CandleView::pxPerOctave() const {
	const float gap = (cylinderBottom() - cylinderTop()) / static_cast<float>(cdl::kRings);
	return gap * kRingsPerOctave;
}

void CandleView::placeDripForTest(int ring, float y) noexcept {
	Drip& d = drips_[0];
	d = Drip {};
	d.on = true;
	d.angle = 0.5f * kPi;
	d.y = y;
	d.ring = ring;
	d.trail.fill(y);
}

void CandleView::stepMotion(float dt) {
	if (dt <= 0.0f || !model_.live) {
		return;
	}
	const bool stop = stopping();
	const float ry = radiusY();
	const bool pool = handleShown(Pool) && controlOf(Pool).value() > cdl::kPoolLog2Min + 1.0e-6;
	const float landY = pool ? poolY(controlOf(Pool).value() + model_.poolShift) : cylinderBottom() + 2.0f * ry;
	// NEW DRIPS where wax is running: a ring's rate is its running share of its level.
	if (!stop) {
		for (int r = 0; r < cdl::kRings; ++r) {
			const float share = model_.running[static_cast<size_t>(r)] * model_.rings[static_cast<size_t>(r)];
			if (share < 0.03f || model_.fall[static_cast<size_t>(r)] <= 0.0f || motionUnit() >= kDripsPerSecond * share * dt) {
				continue;
			}
			for (Drip& d : drips_) {
				if (!d.on) {
					d = Drip {};
					d.on = true;
					d.angle = kPi * (0.12f + 0.76f * motionUnit()) - rotation();
					d.y = ringY(r) + ry * std::sin(d.angle + rotation());
					d.ring = r;
					d.trail.fill(d.y);
					break;
				}
			}
		}
	}
	// EVERY DRIP FALLS at the speed the engine gives the ring it is passing; on the pool it ripples and is gone.
	for (Drip& d : drips_) {
		if (!d.on) {
			continue;
		}
		const int ring = ringAtY(d.y - ry * std::sin(d.angle + rotation()));
		const float octaves = std::max(0.0f, model_.fall[static_cast<size_t>(ring)]);
		const float dy = std::min(octaves * pxPerOctave() * dt, 0.5f * plotBounds().height());
		for (size_t i = d.trail.size() - 1; i > 0; --i) {
			d.trail[i] = d.trail[i - 1];
		}
		d.trail[0] = d.y;
		d.y += dy;
		d.age += dt;
		d.still = dy > 0.05f ? 0.0f : d.still + dt;
		if (d.y >= landY) {
			if (pool) {
				for (Ripple& rp : ripples_) {
					if (!rp.on) {
						const float a = d.angle + rotation();
						rp = { true, centreX() + radiusX() * kSplatRing * std::cos(a), 0.0f, a, d.ring };
						break;
					}
				}
			}
			d = Drip {};
		}
		else if (d.still > 0.6f || stop) {
			d = Drip {};
		}
	}
	for (Ripple& rp : ripples_) {
		if (rp.on && (rp.age += dt) >= kRippleSeconds) {
			rp = Ripple {};
		}
	}
	// SMOKE, rising from the flame's tip, swaying, fading.
	if (!stop && model_.smoke > 0.02f && motionUnit() < kWispsPerSecond * model_.smoke * dt) {
		for (Wisp& w : wisps_) {
			if (!w.on) {
				w = { true, centreX() + 3.0f * (motionUnit() - 0.5f), heatY(controlOf(Heat).value()), 0.0f, kTwoPi * motionUnit() };
				break;
			}
		}
	}
	for (Wisp& w : wisps_) {
		if (!w.on) {
			continue;
		}
		w.age += dt;
		w.y -= 22.0f * dt;
		w.x += 6.0f * std::sin(w.phase + 3.0f * w.age) * dt;
		if (w.age >= kWispSeconds || w.y < plotBounds().y()) {
			w = Wisp {};
		}
	}
	// THE FLAME's OWN SWAY, quicker the hotter.
	sway_ = std::fmod(sway_ + dt * (2.0f + 6.0f * static_cast<float>(controlOf(Heat).value())), kTwoPi);
}

//--------------------------------------------------------------------------------------------------//
// THE DRAWING.                                                                                       //
//--------------------------------------------------------------------------------------------------//

void CandleView::drawAxis(visage::Canvas& canvas) const {
	const float x = axisX();
	canvas.setColor(withAlpha(kLine, 0.9f));
	canvas.segment(x, cylinderTop(), x, cylinderBottom(), 1.0f, true);
	const visage::Font label = font(kKnobLabelSize);
	for (double decade = 10.0; decade <= 10000.0; decade *= 10.0) {
		for (int m = 1; m <= 9; ++m) {
			const double hz = decade * m;
			if (hz < cdl::kRingLowHz || hz > cdl::kRingHighHz) {
				continue;
			}
			const float y = yOfHz(hz);
			const bool major = m == 1;
			canvas.setColor(withAlpha(major ? kMuted : kLine, major ? 0.9f : 0.8f));
			canvas.segment(x - (major ? 4.0f : 2.0f), y, x, y, 1.0f, true);
			if (major && decade >= 100.0) {
				const char* text = decade >= 10000.0 ? "10k" : decade >= 1000.0 ? "1k" : "100";
				canvas.setColor(kMuted);
				canvas.text(text, label, visage::Font::kRight, plotBounds().x(), y - 5.0f, kAxisWidth - 6.0f, 10.0f);
			}
		}
	}
}

void CandleView::drawRings(visage::Canvas& canvas) const {
	const float cx = centreX();
	const float rx = radiusX();
	const float ry = radiusY();
	const bool stop = stopping();
	const auto levelOf = [&](int r) {
		const float level = model_.live ? model_.rings[static_cast<size_t>(r)] : 0.0f;
		// IN STOP A BAND IS AS BRIGHT AS IT IS FAST: a stopped band goes dark.
		return stop ? level * (0.3f + 0.7f * model_.stopSpeeds[static_cast<size_t>(stopBandOf(r))]) : level;
	};
	// THE MERIDIANS, ring to ring, each piece in the colour of the ring it leaves; the wireframe turns with the record,
	// the front ones bright and the back ones dim.
	const float turn = rotation();
	for (int m = 0; m < kMeridianCount; ++m) {
		const float a = turn + kTwoPi * static_cast<float>(m) / kMeridianCount;
		const float front = std::sin(a);
		const float x = cx + rx * std::cos(a);
		const float dy = ry * front;
		for (int r = 0; r + 1 < cdl::kRings; ++r) {
			canvas.setColor(withAlpha(ringColour(r), front > 0.0f ? 0.22f + 0.3f * levelOf(r) : 0.08f + 0.1f * levelOf(r)));
			canvas.segment(x, ringY(r) + dy, x, ringY(r + 1) + dy, 0.8f, true);
		}
	}
	// THE RINGS: the wax's history, written at the front and carried round, each column of a ring as bright and as heavy
	// as the band was loud when it passed the front; dim and dashed round the back. With the motion reduced the candle
	// stands still, so the rings show the level now.
	const float column = kTwoPi / static_cast<float>(kWaxColumns);
	for (int r = 0; r < cdl::kRings; ++r) {
		const float level = levelOf(r);
		const float y = ringY(r);
		const uint32_t colour = ringColour(r);
		if (reducedMotion_ || !model_.live) {
			canvas.setColor(withAlpha(colour, 0.12f + 0.25f * level));
			ellipseArc(canvas, cx, y, rx, ry, kPi, kTwoPi, 16, 0.8f, true);
			canvas.setColor(withAlpha(colour, 0.3f + 0.7f * level));
			ellipseArc(canvas, cx, y, rx, ry, 0.0f, kPi, 16, 0.8f + 1.2f * level, false);
		} else {
			for (int c = 0; c < kWaxColumns; ++c) {
				const float h = model_.wax[static_cast<size_t>(r)][static_cast<size_t>(c)];
				const float a = turn + column * static_cast<float>(c);
				const float depth = 0.5f + 0.5f * std::sin(a); // 1 nearest the viewer, 0 furthest
				const bool back = std::sin(a) < 0.0f;
				if (back && c % 2 == 1) {
					continue; // the back dashed, the dashes fixed on the wax so they turn with it
				}
				const float dim = 0.12f + 0.25f * h;
				const float bright = 0.3f + 0.7f * h;
				canvas.setColor(withAlpha(colour, dim + depth * depth * (bright - dim)));
				const float thick = back ? 0.8f : 0.8f + 1.2f * h * depth;
				ellipseArc(canvas, cx, y, rx, ry, a - 0.5f * column, a + 0.5f * column, 2, thick, false);
			}
		}
		// THE VERTICES: a dot where each front meridian meets the ring.
		for (int m = 0; m < kMeridianCount; ++m) {
			const float a = turn + kTwoPi * static_cast<float>(m) / kMeridianCount;
			if (std::sin(a) <= 0.0f) {
				continue;
			}
			const float vx = cx + rx * std::cos(a);
			const float vy = y + ry * std::sin(a);
			const float d = 1.2f + 0.8f * level;
			canvas.circle(vx - 0.5f * d, vy - 0.5f * d, d);
		}
	}
}

void CandleView::drawDrips(visage::Canvas& canvas) const {
	if (!model_.live) {
		return;
	}
	if (!reducedMotion_) {
		// THE DRIPS IN FLIGHT: a trail of where each has been, fainter the older, and a diamond at its tip; one turned to
		// the back of the candle is dim.
		const float rx = radiusX();
		const float cx = centreX();
		for (const Drip& d : drips_) {
			if (!d.on) {
				continue;
			}
			const float a = d.angle + rotation();
			const float x = cx + rx * std::cos(a);
			const float shade = std::sin(a) > 0.0f ? 1.0f : 0.35f;
			const float fade = std::clamp(1.0f - d.still / 0.6f, 0.0f, 1.0f) * shade;
			float y0 = d.y;
			for (size_t i = 0; i < d.trail.size(); ++i) {
				const float y1 = d.trail[i];
				canvas.setColor(withAlpha(ringColour(ringAtY(y0)), fade * (0.85f - 0.12f * static_cast<float>(i))));
				canvas.segment(x, y1, x, std::max(y1 + 0.5f, y0), 1.2f, true);
				y0 = y1;
			}
			canvas.setColor(withAlpha(ringColour(ringAtY(d.y)), 0.95f * fade));
			wireDiamond(canvas, x, d.y, 2.5f, 1.0f);
		}
		return;
	}
	const float cx = centreX();
	const float rx = radiusX();
	const float ry = radiusY();
	const float gap = (cylinderBottom() - cylinderTop()) / static_cast<float>(cdl::kRings);
	for (int r = 0; r < cdl::kRings; ++r) {
		// A RING's DRIP: its running share of its level, a streak down the front whose tip (the diamond) is where the wax
		// is now and whose trail goes back up the rings it has run past.
		const float share = model_.running[static_cast<size_t>(r)] * model_.rings[static_cast<size_t>(r)];
		if (share < 0.04f) {
			continue;
		}
		const float golden = static_cast<float>(r) * 0.618034f + 0.37f;
		const float a = kPi * (0.18f + 0.64f * (golden - std::floor(golden)));
		const float x = cx + rx * std::cos(a);
		const float dy = ry * std::sin(a);
		const float tip = ringY(r) + dy;
		const float top = std::max(cylinderTop() + dy, tip - share * 4.0f * gap);
		if (tip - top < 2.0f) {
			continue;
		}
		const float step = std::max(1.0f, 0.5f * gap);
		for (float y = top; y < tip; y += step) {
			const float y1 = std::min(tip, y + step);
			const float along = (y1 - top) / (tip - top); // fainter towards the trail's top
			canvas.setColor(withAlpha(ringColour(ringAtY(y1 - dy)), 0.2f + 0.7f * along));
			canvas.segment(x, y, x, y1, 1.2f, true);
		}
		canvas.setColor(withAlpha(ringColour(r), 0.95f));
		wireDiamond(canvas, x, tip, 2.5f, 1.0f);
	}
}

void CandleView::drawStop(visage::Canvas& canvas) const {
	// THE BANDS' EDGES: a dashed ellipse at each split, and a speed bar per band right of the candle.
	const float cx = centreX();
	const float rx = radiusX();
	const float ry = radiusY();
	canvas.setColor(withAlpha(kMuted, 0.7f));
	for (const double split : cdl::kStopSplitHz) {
		ellipseArc(canvas, cx, yOfHz(split), rx + 3.0f, ry, 0.0f, kTwoPi, 24, 0.8f, true);
	}
	const float x0 = cx + rx + 8.0f;
	const float maxW = std::max(4.0f, plotBounds().right() - 2.0f - x0);
	for (int b = 0; b < cdl::kStopBands; ++b) {
		const double lo = b == 0 ? cdl::kRingLowHz : cdl::kStopSplitHz[static_cast<size_t>(b - 1)];
		const double hi = b + 1 == cdl::kStopBands ? cdl::kRingHighHz : cdl::kStopSplitHz[static_cast<size_t>(b)];
		const float yTop = yOfHz(hi);
		const float yBot = yOfHz(lo);
		const float h = std::clamp(yBot - yTop - 3.0f, 2.0f, 7.0f);
		const float y = 0.5f * (yTop + yBot) - 0.5f * h;
		const float t = static_cast<float>(std::log(std::sqrt(lo * hi) / cdl::kRingLowHz) / std::log(cdl::kRingHighHz / cdl::kRingLowHz));
		const uint32_t colour = warmAt(t);
		const float speed = model_.live ? model_.stopSpeeds[static_cast<size_t>(b)] : 1.0f;
		canvas.setColor(withAlpha(colour, 0.55f));
		canvas.rectangleBorder(x0, y, maxW, h, 1.0f);
		canvas.setColor(withAlpha(colour, 0.85f));
		canvas.rectangle(x0, y, speed * maxW, h);
	}
}

void CandleView::drawPool(visage::Canvas& canvas) const {
	const float cx = centreX();
	const float rx = radiusX();
	const float ry = radiusY();
	const double value = controlOf(Pool).value();
	const bool on = cdl::poolOn(static_cast<float>(value));
	const float py = on ? poolY(value + model_.poolShift) : cylinderBottom();
	const float alpha = on ? 0.85f : 0.3f;
	const uint32_t colour = warmAt(static_cast<float>((cylinderBottom() - py) / std::max(1.0f, cylinderBottom() - cylinderTop())));
	// THE POOL's RINGS: wire ellipses round the candle, the back halves dashed; dashed all round while it is off.
	for (const float s : kPoolRings) {
		canvas.setColor(withAlpha(colour, alpha * 0.45f));
		ellipseArc(canvas, cx, py, rx * s, ry * s, kPi, kTwoPi, 20, 0.8f, true);
		canvas.setColor(withAlpha(colour, alpha));
		ellipseArc(canvas, cx, py, rx * s, ry * s, 0.0f, kPi, 20, 1.0f, !on);
	}
	if (!on) {
		canvas.setColor(kMuted);
		canvas.text("Off", font(kKnobLabelSize), visage::Font::kCenter, cx - poolRadiusX(), py - 5.0f, poolRadiusX() - rx, 10.0f);
	}
	// THE RECORD's TURN: a groove marker from the inner edge to the rim, going round with the platter.
	const float a = kTwoPi * model_.turn;
	canvas.setColor(withAlpha(warmAt(0.9f), alpha));
	canvas.segment(cx + rx * kPoolRings[0] * std::cos(a), py + ry * kPoolRings[0] * std::sin(a),
	               cx + rx * kPoolRings[2] * std::cos(a), py + ry * kPoolRings[2] * std::sin(a), 1.2f, true);
	// THE SPLATS, where the candle meets the pool: each lands just outside the wall with a ring spreading on the pool,
	// then leaves a mark that rides round with the turn and fades. One round the
	// back is behind the candle: dim.
	for (const Mark& m : model_.marks) {
		if (m.age >= kMarkLife) {
			continue;
		}
		const float fade = 1.0f - static_cast<float>(m.age) / static_cast<float>(kMarkLife);
		const visage::Point p = markAt(m.place);
		const double at = static_cast<double>(kTwoPi) * (static_cast<double>(m.place) + static_cast<double>(model_.turn));
		const float shade = std::sin(at) >= 0.0 ? 1.0f : 0.3f;
		const uint32_t hot = warmAt(0.95f);
		if (m.age < kBurstLife) {
			const float t = static_cast<float>(m.age + 1) / static_cast<float>(kBurstLife); // 0..1 through the burst
			const float burst = (1.0f - t) * shade * (0.5f + 0.5f * m.level);
			// THE RING on the pool, spreading.
			const float ring = (3.0f + 12.0f * m.level) * t;
			canvas.setColor(withAlpha(hot, 0.7f * burst));
			ellipseArc(canvas, p.x, p.y, ring, ring * kTilt, 0.0f, kTwoPi, 18, 1.0f, false);
		}
		const float d = 2.5f + 4.0f * m.level;
		canvas.setColor(withAlpha(hot, shade * fade * (0.45f + 0.55f * m.level)));
		canvas.circle(p.x - 0.5f * d, p.y - 0.5f * d, d);
	}
}

void CandleView::drawBlobs(visage::Canvas& canvas) const {
	if (!model_.live) {
		return;
	}
	const float cx = centreX();
	const float rx = radiusX();
	for (const Blob& b : model_.blobs) {
		if (b.height < 0.0f) {
			continue;
		}
		const float y = cylinderBottom() - b.height * (cylinderBottom() - cylinderTop());
		const float x = cx + b.side * rx * 0.9f;
		const uint32_t colour = blendColour(ringColour(ringAtY(y)), tokens::kBone, 0.25f);
		// A DOTTED TRAIL above it, back up the way it fell.
		for (int k = 1; k <= 4; ++k) {
			canvas.setColor(withAlpha(colour, 0.7f - 0.15f * static_cast<float>(k)));
			const float ty = y - kBlobRadius - 1.0f - 4.0f * static_cast<float>(k);
			canvas.circle(x - 0.7f, ty - 0.7f, 1.4f);
		}
		// A WIRE SPHERE: the outline and two ellipses through it.
		canvas.setColor(withAlpha(colour, 0.95f));
		canvas.ring(x - kBlobRadius, y - kBlobRadius, 2.0f * kBlobRadius, 1.0f);
		ellipseArc(canvas, x, y, kBlobRadius, 0.35f * kBlobRadius, 0.0f, kTwoPi, 12, 0.7f, false);
		ellipseArc(canvas, x, y, 0.35f * kBlobRadius, kBlobRadius, 0.0f, kTwoPi, 12, 0.7f, false);
	}
}

void CandleView::drawWisps(visage::Canvas& canvas) const {
	// SMOKE: short grey strokes rising and swaying, fading as they go.
	for (const Wisp& w : wisps_) {
		if (!w.on) {
			continue;
		}
		const float u = w.age / kWispSeconds;
		canvas.setColor(withAlpha(kMuted, 0.6f * (1.0f - u)));
		const float bend = 2.0f * std::sin(w.phase + 3.0f * w.age);
		canvas.segment(w.x, w.y, w.x + bend, w.y - 4.0f, 0.8f, true);
	}
}

void CandleView::drawRipples(visage::Canvas& canvas) const {
	// A DRIP's LANDING on the pool: a ring opening out where it fell, fading.
	if (!handleShown(Pool)) {
		return;
	}
	// IT LANDS JUST OUTSIDE THE CANDLE's WALL, where the candle meets the pool: a flash, then two rings opening out one
	// after the other, in its own ring's colour; one round the back is behind the candle, dim.
	const float py = poolY(controlOf(Pool).value() + model_.poolShift);
	for (const Ripple& rp : ripples_) {
		if (!rp.on) {
			continue;
		}
		const float y = py + radiusY() * kSplatRing * std::sin(rp.angle);
		const float shade = std::sin(rp.angle) >= 0.0f ? 1.0f : 0.3f;
		const uint32_t colour = ringColour(rp.ring);
		const float u = rp.age / kRippleSeconds;
		if (u < 0.2f) {
			const float f = 1.0f - u / 0.2f;
			canvas.setColor(withAlpha(warmAt(0.95f), shade * f));
			wireDiamond(canvas, rp.x, y, 3.0f + 3.0f * (1.0f - f), 1.2f);
		}
		for (int k = 0; k < 2; ++k) {
			const float v = (u - 0.25f * static_cast<float>(k)) / (1.0f - 0.25f * static_cast<float>(k));
			if (v <= 0.0f) {
				continue;
			}
			const float r = 3.0f + 22.0f * std::sqrt(v);
			canvas.setColor(withAlpha(colour, shade * 0.9f * (1.0f - v)));
			ellipseArc(canvas, rp.x, y, r, r * kTilt * 2.0f, 0.0f, kTwoPi, 20, k == 0 ? 1.4f : 1.0f, false);
		}
	}
}

void CandleView::drawFlame(visage::Canvas& canvas) const {
	// NESTED OUTLINE TEARDROPS from the top ring up to Heat's handle, the tip swaying with the engine's flicker.
	const float cx = centreX();
	const float base = ringY(cdl::kRings - 1);
	const float tipY = heatY(controlOf(Heat).value());
	const float h = std::max(2.0f, base - tipY);
	const float w = std::clamp(0.32f * h, 3.0f, 0.5f * radiusX());
	// THE ENGINE's FLICKER, and the flame's own small sway, the hotter the more (none under reduced motion).
	const float own = reducedMotion_ ? 0.0f : 0.35f * static_cast<float>(controlOf(Heat).value()) * std::sin(sway_);
	const float flicker = std::clamp((model_.live ? model_.flame : 0.0f) + own, -1.0f, 1.0f);
	constexpr std::array<float, 3> kScales { 1.0f, 0.68f, 0.38f };
	constexpr int kSteps = 14;
	for (size_t k = 0; k < kScales.size(); ++k) {
		const float s = kScales[k] * (1.0f + 0.06f * flicker * static_cast<float>(k));
		const float th = h * s;
		const float tw = w * kScales[k];
		canvas.setColor(withAlpha(warmAt(0.05f + 0.47f * static_cast<float>(k)), 0.95f));
		for (const float side : { -1.0f, 1.0f }) {
			float px = cx;
			float py = base;
			for (int i = 1; i <= kSteps; ++i) {
				const float u = static_cast<float>(i) / static_cast<float>(kSteps);
				const float half = tw * 2.0f * std::sqrt(u * (1.0f - u)) * std::pow(1.0f - u, 0.4f);
				const float x = cx + side * half + 3.0f * flicker * u * u;
				const float y = base - u * th;
				canvas.segment(px, py, x, y, 1.0f, true);
				px = x;
				py = y;
			}
		}
	}
}

void CandleView::draw(visage::Canvas& canvas) {
	const visage::Bounds plot = plotBounds();
	if (plot.width() <= 0.0f || plot.height() <= 0.0f) {
		return;
	}
	canvas.setColor(kSurfaceRaised);
	canvas.roundedRectangle(plot.x(), plot.y(), plot.width(), plot.height(), 2.0f);
	drawAxis(canvas);
	const bool stop = stopping();
	if (!stop && handleShown(Pool)) {
		drawPool(canvas);
	}
	drawRings(canvas);
	if (stop) {
		drawStop(canvas);
	}
	else {
		drawRipples(canvas);
		drawDrips(canvas);
		drawBlobs(canvas);
		drawWisps(canvas);
	}
	drawFlame(canvas);

	// THE HANDLES, last: modulation under and over each, as every plot handle draws it.
	for (int h = 0; h < kHandles; ++h) {
		if (!handleShown(h)) {
			continue;
		}
		const visage::Point at = handleCentre(h);
		const ModHandle& mod = mods_[static_cast<size_t>(h)];
		mod.drawUnder(canvas, at.x, at.y, kHandleRadius);
		canvas.setColor(h == Heat ? kAccent : kSurfaceRaised);
		canvas.circle(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius);
		if (h == Pool) {
			canvas.setColor(kAccent);
			canvas.ring(at.x - kHandleRadius, at.y - kHandleRadius, 2.0f * kHandleRadius, 1.5f);
		}
		mod.drawOver(canvas, at.x, at.y, kHandleRadius);
	}

	// THE LABELS, while the picture is hovered or a handle is in the hand: the names, the active one with its value.
	if (hovering_ || dragging_ >= 0) {
		const visage::Font label = font(kKnobLabelSize);
		constexpr float kW = 90.0f;
		constexpr float kH = 11.0f;
		const int active = dragging_ >= 0 ? dragging_ : hovered_;
		for (int h = 0; h < kHandles; ++h) {
			if (!handleShown(h)) {
				continue;
			}
			const visage::Point at = handleCentre(h);
			const bool isActive = h == active;
			float x = at.x + kHandleRadius + 4.0f;
			const float y = std::clamp(at.y - 0.5f * kH - (h == Pool ? kH : 0.0f), plot.y() + 2.0f,
			                           std::max(plot.y() + 2.0f, plot.bottom() - kH - 2.0f));
			bool rightAligned = false;
			if (x + kW > plot.right() - 2.0f) {
				x = at.x - kHandleRadius - 4.0f - kW;
				rightAligned = true;
			}
			x = std::clamp(x, plot.x() + 2.0f, std::max(plot.x() + 2.0f, plot.right() - kW - 2.0f));
			canvas.setColor(isActive ? kInk : withAlpha(kMuted, 0.9f));
			canvas.text(labelOf(h, isActive), label, rightAligned ? visage::Font::kRight : visage::Font::kLeft, x, y, kW, kH);
		}
	}
}

} // namespace feathers::ui
