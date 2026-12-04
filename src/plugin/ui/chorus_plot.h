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

#include "backplane/device_host.h"
#include "fx/chorus/chorus_response.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <memory>
#include <vector>

// THE CHORUS'S PICTURE — two strips in one frame.
//
//   TOP, THE TAPS: each tap's delay over two cycles of the sweep (one thin line per tap, left ear cool, right ear warm), the band the sweep covers, a cursor at
//   the sweep's published phase, and two handles: a circle at the right edge on the centre delay (a drag up and down is Delay) and a square on the band's top edge
//   (Depth). The delays are the engine's own (`fx::chorus::sweptDelay`), at the MODULATED settings, so the picture moves with what sounds.
//
//   BOTTOM, THE MONO FOLD: the magnitude of (L + R) / 2 for a mono input, from 100 Hz to 10 kHz, at the sweep's published phase (`monoFoldDb`), with the output's
//   correlation as a number. A notch there is a place a listener on a mono speaker loses the sound; Mono safe fills it in, and Wide is flat by construction.
//   Feedback is not in the picture.
//
// **A DRAG ON THE TOP STRIP IS RELATIVE TO THE PRESS** (the Phaser's rule): the handle does not jump to the pointer, and a press writes nothing. With a source armed
// the same drag is the control's ROUTE amount (`Knob`'s gesture), vertical, as every plot here does it. The knobs stay: they are the controls' faces, and the handles
// follow them.
//
// **IT DOES NOTHING AT REST**: `update()` recomputes only when the settings or the published phase or correlation moved.

namespace feathers::ui {

class ModState;
class EditHistory;

/// THE DEVICE'S SETTINGS AS THE HOST HOLDS THEM, the params modulated or stored.
[[nodiscard]] fx::chorus::Settings chorusSettingsAt(const backplane::DeviceHost& host, DeviceInstanceId id, bool modulated);

class ChorusPlot final : public visage::Frame, public TooltipSource {
public:
	/// @param large the window's size: axis labels.
	ChorusPlot(backplane::DeviceHost& host, DeviceInstanceId id, bool large);

	void draw(visage::Canvas& canvas) override;
	void resized() override;
	const char* tooltipAt(visage::Point local) const override;
	void offeredControls(std::vector<Offered>& out) const override;
	void setModulation(ModState* mod, EditHistory* history);

	/// RECOMPUTE IF AN INPUT CHANGED, and report whether the picture is out of date.
	bool update();

	static constexpr float kInset = 6.0f;
	static constexpr float kCaptionHeight = 11.0f;
	/// THE TAPS' AXIS RUNS 0 to this many milliseconds, drawn on a square-root scale so the short delays have room.
	static constexpr double kTopMs = 46.0;
	static constexpr double kFoldLowHz = 100.0;
	static constexpr double kFoldHighHz = 10000.0;
	static constexpr float kFoldTopDb = 6.0f;
	static constexpr float kFoldBottomDb = -24.0f;

	static constexpr const char* kTapsTip =
	    "Drag: the taps' centre delay up and down. The square on the band's top edge sets how far they sweep (Depth)";
	static constexpr const char* kFoldTip =
	    "The mono fold: what the output sounds like summed to one channel, from 100 Hz to 10 kHz. A dip is a place the chorus thins out on a mono speaker; Mono safe fills it in. "
	    "Wide is flat by construction. Feedback is not drawn";

	//----------------------------------------------------------------------------------------------//
	// TEST SEAMS — the plotted VALUES and the geometry.                                              //
	//----------------------------------------------------------------------------------------------//
	[[nodiscard]] float tapsTop() const noexcept;
	[[nodiscard]] float tapsBottom() const noexcept;
	[[nodiscard]] float foldTop() const noexcept;
	[[nodiscard]] float foldBottom() const noexcept;
	/// THE AXIS: milliseconds to y in the top strip, and back.
	[[nodiscard]] float msToY(double ms) const noexcept;
	[[nodiscard]] double yToMs(float y) const noexcept;
	[[nodiscard]] float hzToX(double hz) const noexcept;
	[[nodiscard]] float dbToFoldY(double db) const noexcept;
	/// WHERE THE HANDLES ARE, at the drawn settings.
	[[nodiscard]] float delayHandleY() const noexcept;
	[[nodiscard]] float delayHandleX() const noexcept;
	[[nodiscard]] float depthHandleY() const noexcept;
	[[nodiscard]] float depthHandleX() const noexcept;
	[[nodiscard]] float cursorX() const noexcept;
	/// THE PLOTTED DELAY OF EAR `ear` TAP `tap` AT COLUMN `i` of `trajectoryPoints()`, in milliseconds.
	[[nodiscard]] double trajectoryMsForTest(int ear, int tap, size_t i) const noexcept;
	[[nodiscard]] size_t trajectoryPoints() const noexcept { return kTrajectoryPoints; }
	[[nodiscard]] double foldDbForTest(size_t i) const noexcept { return foldDb_[i]; }
	[[nodiscard]] size_t foldPoints() const noexcept { return foldDb_.size(); }
	[[nodiscard]] double foldHzForTest(size_t i) const noexcept;
	[[nodiscard]] const fx::chorus::Settings& drawnSettingsForTest() const noexcept { return drawn_; }
	[[nodiscard]] double drawnPhaseForTest() const noexcept { return drawnPhase_; }
	[[nodiscard]] int recomputesForTest() const noexcept { return recomputes_; }
	[[nodiscard]] float drawnCorrelationForTest() const noexcept { return drawnCorrelation_; }
	[[nodiscard]] bool drawnHeardForTest() const noexcept { return drawnHeard_; }

private:
	static constexpr size_t kTrajectoryPoints = 96;

	[[nodiscard]] DeviceControl& control(fx::chorus::Param p) const;
	[[nodiscard]] double tapMs(int ear, int tap, double phase) const noexcept;
	[[nodiscard]] float foldHeight() const noexcept;
	void recompute();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	bool large_ = false;
	mutable std::vector<std::unique_ptr<DeviceControl>> controls_;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;

	fx::chorus::Settings drawn_ {};
	double drawnPhase_ = 0.0;
	float drawnCorrelation_ = 0.0f;
	bool drawnHeard_ = false;
	double drawnRate_ = 0.0;
	bool computed_ = false;
	bool drawnArmed_ = false;
	float drawnAmount_ = 0.0f;
	int recomputes_ = 0;
	std::vector<double> foldDb_;

	enum class Handle { None, Delay, Depth };
	struct Drag {
		bool active = false;
		bool route = false;
		bool open = false;
		Handle handle = Handle::None;
		float startY = 0.0f;
		float anchor = 0.0f;
		double startValue = 0.0;
		double startMs = 0.0;
		bool fine = false;
	} drag_ {};

	[[nodiscard]] Handle handleAt(visage::Point p) const noexcept;
	[[nodiscard]] double valueForDrag(float y) const noexcept;
};

} // namespace feathers::ui
