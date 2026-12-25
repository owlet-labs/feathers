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

#include "plugin/ui/featherverb_cloud_view.h"

#include "plugin/ui/celestial.h" // reducedMotionRequested
#include "plugin/ui/mod_route_menu.h"
#include "plugin/ui/theme.h"
#include "plugin/ui/value_announce.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace feathers::ui {

namespace fv = fx::featherverb;

namespace {

constexpr double kAxisLowHz = 20.0;
constexpr double kAxisHighHz = 20000.0;

/// Quiet to loud: deep violet, magenta, warm orange, near white.
visage::Color heat(float v, float alpha) {
	struct Stop {
		float at, r, g, b;
	};
	static constexpr Stop kStops[] = { { 0.0f, 58, 34, 92 }, { 0.35f, 150, 62, 150 }, { 0.6f, 229, 100, 140 },
		                               { 0.82f, 244, 180, 100 }, { 1.0f, 255, 250, 225 } };
	const float t = std::clamp(v, 0.0f, 1.0f);
	size_t i = 0;
	while (i + 2 < std::size(kStops) && t > kStops[i + 1].at) {
		++i;
	}
	const Stop& a = kStops[i];
	const Stop& b = kStops[i + 1];
	const float f = (t - a.at) / (b.at - a.at);
	return visage::Color(alpha, (a.r + (b.r - a.r) * f) / 255.0f, (a.g + (b.g - a.g) * f) / 255.0f,
	                     (a.b + (b.b - a.b) * f) / 255.0f);
}

/// A fixed number in -1..1 for a point: the same every frame, so a cloud at rest does not shimmer.
float jitter(uint32_t band, uint32_t point, uint32_t salt) {
	uint32_t h = band * 2654435761u ^ (point + 1u) * 2246822519u ^ salt * 3266489917u;
	h ^= h >> 15;
	h *= 2246822519u;
	h ^= h >> 13;
	return static_cast<float>(h & 0xffffu) / 32767.5f - 1.0f;
}

/// A point's height off its band, in band spacings: a bell 0.8 of a spacing wide (one sigma), so neighbouring bands run
/// into each other and a step between them does not read as an edge; nothing past two sigma.
float heightOff(uint32_t band, uint32_t point) {
	constexpr float kSigma = 0.8f;
	for (uint32_t salt = 16; salt < 48; salt += 2) { // Box and Muller's, drawn again while it falls outside
		const float a = std::max(1.0e-4f, 0.5f + 0.5f * jitter(band, point, salt));
		const float z = std::sqrt(-2.0f * std::log(a)) * std::cos(3.14159265f * jitter(band, point, salt + 1));
		if (std::fabs(z) <= 2.0f) {
			return kSigma * z;
		}
	}
	return 0.0f;
}

} // namespace

FeatherverbCloud::FeatherverbCloud(backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& highPass,
                                   device::Modulatable& lowPass)
    : host_(host), device_(device), controls_ { &highPass, &lowPass } {
	still_ = reducedMotionRequested();
	dots_.reserve(fv::kCloudBands * (kPointsPerBand + 8));
	for (int h = 0; h < kHandles; ++h) {
		mods_[static_cast<size_t>(h)] = ModHandle({ ModHandleAxis { controls_[static_cast<size_t>(h)], false, [this](double v) {
			                                                           return yOfHz(std::exp2(v));
		                                                           } } });
	}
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
		const visage::Point at { e.position.x, handleY(which) };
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
			controlOf(dragging_).setValue(valueAtY(e.position.y));
		}
		redraw();
	};
	onMouseUp() = [this](const visage::MouseEvent&) {
		if (dragging_ < 0) {
			return;
		}
		if (!mods_[static_cast<size_t>(dragging_)].endRoute() && gestureOpen_) {
			controlOf(dragging_).endGesture();
			announceControl(*this, controlOf(dragging_));
		}
		gestureOpen_ = false;
		dragging_ = -1;
		redraw();
	};
	installTooltipHover(*this, *this);
}

float FeatherverbCloud::yOfHz(double hz) const {
	const double t = std::log(std::clamp(hz, kAxisLowHz, kAxisHighHz) / kAxisLowHz) / std::log(kAxisHighHz / kAxisLowHz);
	return static_cast<float>((1.0 - t) * (height() - 2.0f * kMargin)) + kMargin;
}

double FeatherverbCloud::valueAtY(float y) const {
	const double t = 1.0 - std::clamp((y - kMargin) / std::max(1.0f, height() - 2.0f * kMargin), 0.0f, 1.0f);
	const device::ParamDesc& d = controlOf(dragging_).desc();
	return std::clamp(std::log2(kAxisLowHz * std::pow(kAxisHighHz / kAxisLowHz, t)), d.min, d.max);
}

float FeatherverbCloud::handleY(int which) const { return yOfHz(std::exp2(controlOf(which).value())); }

visage::Point FeatherverbCloud::handleCentre(int which) const {
	return { width() * (which == HighPass ? 0.56f : 0.76f), handleY(which) };
}

int FeatherverbCloud::handleAt(visage::Point p) const {
	int best = -1;
	float near = kGrab;
	for (int h = 0; h < kHandles; ++h) {
		const float d = std::fabs(p.y - handleY(h));
		if (d <= near) {
			near = d;
			best = h;
		}
	}
	return best;
}

fv::Settings FeatherverbCloud::settings() const {
	fv::Row row {};
	for (size_t i = 0; i < row.size(); ++i) {
		row[i] = host_.fieldAt(device_, i);
	}
	fv::Settings s = fv::stateOf(row, row.size()).settings;
	// What the click does not hear: a change of these must not run it again.
	s.mix = 1.0f;
	s.dub = false;
	s.subThru = false;
	s.oversample = false;
	s.enabled = true;
	s.inputGainDb = 0.0f;
	return s;
}

bool FeatherverbCloud::updateClick() {
	const fv::Settings now = settings();
	// AFTER THE HAND HAS STOPPED (the same settings two ticks running), since a click is a render.
	const bool settled = now == pending_;
	pending_ = now;
	if (clicked_ && (now == clickOf_ || !settled)) {
		return false;
	}
	click_ = fv::clickResponse(now);
	clickOf_ = now;
	clicked_ = true;
	return true;
}

float FeatherverbCloud::levelOf(float amplitude) {
	const float db = 20.0f * std::log10(std::max(amplitude, 1.0e-9f));
	return std::clamp((db - kFloorDb) / (kFullDb - kFloorDb), 0.0f, 1.0f);
}

bool FeatherverbCloud::tick(const Bands& heard) {
	if (still_) {
		return false;
	}
	const bool had = !dots_.empty();
	for (Dot& dot : dots_) {
		++dot.age;
	}
	std::erase_if(dots_, [](const Dot& dot) { return dot.age >= dot.life; });
	constexpr float kMeanLife = 0.5f * static_cast<float>(kShortestLife + kLongestLife);
	for (uint32_t b = 0; b < fv::kCloudBands; ++b) {
		const fv::CloudBand& band = heard[b];
		const float level = levelOf(band.level);
		if (level <= 0.0f) {
			owed_[b] = 0.0f;
			continue;
		}
		// AS MANY BORN A TICK as keeps the band's standing number: more the louder it is.
		owed_[b] += (4.0f + level * static_cast<float>(kPointsPerBand - 4)) / kMeanLife;
		for (; owed_[b] >= 1.0f; owed_[b] -= 1.0f) {
			const uint32_t n = born_++;
			// Two draws averaged: dense in the middle, thinning out. A little scatter even at no width.
			const float u = 0.5f * (jitter(b, n, 1) + jitter(b, n, 2));
			Dot dot;
			dot.across = band.balance + u * std::min(1.0f, 2.0f * band.width);
			dot.nudge = 10.0f * u;
			dot.up = heightOff(b, n);
			dot.heat = std::clamp(level * (0.75f + 0.25f * jitter(b, n, 4)), 0.0f, 1.0f);
			dot.life = static_cast<uint16_t>(kShortestLife
			                                 + static_cast<int>((0.5f + 0.5f * jitter(b, n, 5))
			                                                    * static_cast<float>(kLongestLife - kShortestLife)));
			dot.serial = n;
			dot.band = static_cast<uint8_t>(b);
			dots_.push_back(dot);
		}
	}
	return had || !dots_.empty();
}

FeatherverbCloud::DotView FeatherverbCloud::viewOf(const Dot& dot) const {
	const float w = width();
	const float spacing = std::fabs(yOfHz(fv::cloudBandHz(1)) - yOfHz(fv::cloudBandHz(0)));
	const float x = std::clamp(w * 0.5f + dot.across * (w * 0.5f - 8.0f) + dot.nudge, 4.0f, w - 4.0f);
	const float y = std::clamp(yOfHz(fv::cloudBandHz(dot.band)) + dot.up * spacing, 4.0f, height() - 4.0f);
	// In over the first fifth of its life, out over the last half.
	const float t = (static_cast<float>(dot.age) + 1.0f) / static_cast<float>(dot.life);
	const float alpha = std::clamp(std::min(t / 0.2f, (1.0f - t) / 0.5f), 0.0f, 1.0f);
	return { x, y, alpha, dot.heat, dot.serial, dot.band };
}

std::vector<FeatherverbCloud::DotView> FeatherverbCloud::dotsForTest() const {
	std::vector<DotView> out;
	for (const Dot& dot : dots_) {
		out.push_back(viewOf(dot));
	}
	return out;
}

bool FeatherverbCloud::refresh() {
	refreshWatch();
	host_.wantReadings(device_);
	bool moved = false;
	Bands live {};
	float loudest = 0.0f;
	if (host_.readingCountAt(device_) >= static_cast<size_t>(fv::Reading::kCount)) {
		for (size_t b = 0; b < fv::kCloudBands; ++b) {
			const size_t at = static_cast<size_t>(fv::Reading::Cloud) + 3 * b;
			live[b] = { host_.readingAt(device_, at), host_.readingAt(device_, at + 1), host_.readingAt(device_, at + 2) };
			loudest = std::max(loudest, live[b].level);
		}
	}
	const bool idle = !(loudest > kQuiet);
	if (still_) { // the still picture moves when its readings do
		for (size_t b = 0; b < fv::kCloudBands; ++b) {
			moved = moved || live[b].level != live_[b].level || live[b].balance != live_[b].balance;
		}
		moved = moved && !idle;
	}
	live_ = live;
	// NOTHING IS BORN OF SILENCE; what is alive lives out its life.
	moved = tick(idle ? Bands {} : live) || moved || idle != idle_;
	idle_ = idle;
	if (idle_) {
		moved = updateClick() || moved;
	}
	for (int h = 0; h < kHandles; ++h) {
		const double v = controlOf(h).value();
		moved = moved || v != shownValues_[static_cast<size_t>(h)];
		shownValues_[static_cast<size_t>(h)] = v;
	}
	if (moved) {
		redraw();
	}
	return moved;
}

void FeatherverbCloud::refreshWatch() {
	ModState* state = routingStateOf(*controls_[0]);
	if (state == watched_) {
		return;
	}
	watched_ = state;
	watch_ = state != nullptr ? state->watch(this) : Watch {};
}

void FeatherverbCloud::offeredControls(std::vector<Offered>& out) const {
	for (device::Modulatable* c : controls_) {
		out.push_back({ c, Road::Gesture });
	}
}

const char* FeatherverbCloud::tooltipAt(visage::Point local) const {
	const int which = handleAt(local);
	if (which == HighPass) {
		return "High pass on what goes into the reverb";
	}
	if (which == LowPass) {
		return "Low pass on what comes out of the reverb";
	}
	return "What the reverb gives back: left to right, low to high, brighter is louder. While nothing plays, what one "
	       "click would give";
}

void FeatherverbCloud::draw(visage::Canvas& canvas) {
	const float w = width();
	const float h = height();
	canvas.setColor(visage::Color(1.0f, 0.047f, 0.027f, 0.047f));
	canvas.roundedRectangle(0.0f, 0.0f, w, h, 4.0f);
	canvas.setColor(withAlpha(kLine, 0.6f));
	canvas.segment(w * 0.5f, 1.0f, w * 0.5f, h - 1.0f, 1.0f, false);
	static constexpr struct {
		double hz;
		const char* name;
	} kMarks[] = { { 100.0, "100 Hz" }, { 1000.0, "1 kHz" }, { 10000.0, "10 kHz" } };
	for (const auto& mark : kMarks) {
		const float y = yOfHz(mark.hz);
		canvas.setColor(withAlpha(kLine, 0.45f));
		canvas.segment(1.0f, y, w - 1.0f, y, 1.0f, false);
		canvas.setColor(kMuted);
		canvas.text(mark.name, font(kKnobLabelSize), visage::Font::kLeft, 6.0f, y - 13.0f, 60.0f, 12.0f);
	}
	canvas.setColor(kInk);
	canvas.text("L", font(kControlSize), visage::Font::kLeft, 6.0f, 4.0f, 14.0f, 14.0f);
	canvas.text("R", font(kControlSize), visage::Font::kRight, w - 20.0f, 4.0f, 14.0f, 14.0f);

	const auto point = [&](float x, float y, float own, float strength, bool glow) {
		const float d = 2.5f + 4.5f * own;
		if (glow && own > 0.7f) {
			canvas.setColor(heat(own, 0.14f * strength));
			canvas.circle(x - d * 1.5f, y - d * 1.5f, d * 3.0f);
		}
		canvas.setColor(heat(own, (0.55f + 0.45f * own) * strength));
		canvas.circle(x - d * 0.5f, y - d * 0.5f, d);
	};
	if (!dots_.empty()) {
		for (const Dot& dot : dots_) {
			const DotView v = viewOf(dot);
			point(v.x, v.y, v.heat, v.alpha, true);
		}
	}
	else if (idle_ || still_) {
		// THE STILL ARRANGEMENT: the click's answer, or under reduced motion the bands as they read.
		const Bands& bands = idle_ ? click_ : live_;
		// The click is heard as a shape, not a level: its loudest band is drawn as a middling one.
		float top = 0.0f;
		for (const fv::CloudBand& b : bands) {
			top = std::max(top, b.level);
		}
		const float gain = idle_ && top > 0.0f ? 0.06f / top : 1.0f;
		const float faint = idle_ ? 0.3f : 1.0f;
		const float spacing = std::fabs(yOfHz(fv::cloudBandHz(1)) - yOfHz(fv::cloudBandHz(0)));
		const float half = w * 0.5f - 8.0f;
		for (uint32_t b = 0; b < fv::kCloudBands; ++b) {
			const fv::CloudBand& band = bands[b];
			const float level = levelOf(band.level * gain);
			if (level <= 0.0f) {
				continue;
			}
			const float y0 = yOfHz(fv::cloudBandHz(b));
			const float centre = w * 0.5f + band.balance * half;
			const float spread = std::min(1.0f, 2.0f * band.width) * half;
			const int points = 4 + static_cast<int>(level * static_cast<float>(kPointsPerBand - 4));
			for (uint32_t i = 0; i < static_cast<uint32_t>(points); ++i) {
				const float u = 0.5f * (jitter(b, i, 1) + jitter(b, i, 2));
				const float own = std::clamp(level * (0.75f + 0.25f * jitter(b, i, 4)), 0.0f, 1.0f);
				const float x = std::clamp(centre + u * (spread + 10.0f), 4.0f, w - 4.0f);
				const float y = std::clamp(y0 + heightOff(b, i) * spacing, 4.0f, h - 4.0f);
				point(x, y, own, faint, !idle_);
			}
		}
	}

	// THE HANDLES, over the cloud.
	for (int k = 0; k < kHandles; ++k) {
		const visage::Point at = handleCentre(k);
		const ModHandle& mod = mods_[static_cast<size_t>(k)];
		canvas.setColor(kAccent);
		canvas.segment(1.0f, at.y, w - 1.0f, at.y, 1.5f, false);
		mod.drawUnder(canvas, at.x, at.y, 5.0f);
		canvas.setColor(kAccent);
		canvas.circle(at.x - 5.0f, at.y - 5.0f, 10.0f);
		mod.drawOver(canvas, at.x, at.y, 5.0f);
		const std::string label = std::string(k == HighPass ? "High pass " : "Low pass ") + controlOf(k).text();
		canvas.setColor(kInk);
		const float ty = at.y > 20.0f ? at.y - 15.0f : at.y + 3.0f;
		canvas.text(label.c_str(), font(kKnobLabelSize), visage::Font::kLeft, at.x + 10.0f, ty, 140.0f, 12.0f);
	}
}

} // namespace feathers::ui
