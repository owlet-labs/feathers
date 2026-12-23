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

#include "backplane/device_host.h"
#include "device/modulatable.h"
#include "fx/marble/marble_types.h"
#include "plugin/ui/frame_watchers.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>
#include <string>
#include <vector>

// THE TRACK — Marble Run's hero, on its card and in its window alike: the run seen from the side, the marbles where
// the engine has them, and the fall and the tilt as handles on it.
//
//   ┌──────────────────────────────┐   THE RAMPS: Levels of them, stacked, even ones running left to right and odd ones
//   │ ◆ HEIGHT    ●                │   back (`marble::acrossOf`), each tilted by Slope, so a marble falling off one's
//   │ ═══════════╲                 │   end lands at the next one's start, on the same side. THE CUP under the last.
//   │      ●      ╲════════════◆   │   THE MARBLES: every slot the engine publishes (its ramp, how far along, how high
//   │   ╱════════════╱ SLOPE       │   above it), drawn on the ramp it is on, hopping as it bounces.
//   │  ╲═══════════  ●     ╰──╯    │   HEIGHT ◆ — the fall, at the top ramp's landing spot: higher is a longer fall.
//   └──────────────────────────────┘   SLOPE ◆ — the top ramp's far end: lower is steeper, a faster roll.
//
// Both handles are one-axis `ModHandle`s along y: dragged they edit their control's base, armed they route a source,
// right-clicked on a route they open the sources menu. While Sync is on the fall is a division, not a drag, and the
// Height handle is not drawn (the honesty rule): the window's Height Beats box sets it.

namespace feathers::ui {

class MarbleView final : public visage::Frame, public TooltipSource {
public:
	MarbleView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& height,
	           device::Modulatable& slope);

	/// READ THE LATEST READINGS. Answers whether anything drawn moved.
	bool refresh();
	/// **THE PICTURE WATCHES THE MODULATION STATE**, as every knob and box does (`PondView::refreshWatch`'s shape): arming or
	/// disarming a source notifies the state's watchers, and a frame that is not one repaints only when something else asks —
	/// so the handles' halo would wait for a mouse move. Found through the nest-aware `routingStateOf` of the handles' own
	/// controls; the card and the window call it once they have handed those controls the state, and `refresh` again (a
	/// state installed after that is found there).
	void refreshWatch();
	/// WHAT A HANDLE'S MODULATION WILL PAINT (`ModHandle::plan`): the halo, the stroke and the dot.
	[[nodiscard]] ModHandlePlan modPlanOf(int handle) const { return mods_[static_cast<size_t>(handle)].plan(); }
	void draw(visage::Canvas& canvas) override;

	void offeredControls(std::vector<Offered>& out) const override;
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;

	static constexpr float kHandleRadius = 5.0f;
	static constexpr float kMarbleRadius = 3.5f;
	/// THE DROP ZONE above the top ramp, as a share of the plot's height: where the Height handle travels.
	static constexpr float kDropShare = 0.26f;
	/// THE CUP under the last ramp, in pixels.
	static constexpr float kCupHeight = 12.0f;
	/// A RAMP'S TILT, as a share of the gap between ramps: Slope 0 .. 1.
	static constexpr float kMinTilt = 0.10f;
	static constexpr float kMaxTilt = 0.70f;

	enum Handle : int { Height, Slope, kHandles };

	//-- geometry, in the view's own coordinates, shared by the drawing, the hit tests and the cases ------------//
	[[nodiscard]] visage::Bounds plotBounds() const;
	[[nodiscard]] int levels() const;
	/// THE RAMPS' LEFT AND RIGHT ENDS.
	[[nodiscard]] float leftX() const;
	[[nodiscard]] float rightX() const;
	/// WHERE RAMP `level`'s TOP END IS (its start for an even ramp, its end for an odd one), and the gap between ramps.
	[[nodiscard]] float rampTop(int level) const;
	[[nodiscard]] float rampGap() const;
	/// HOW FAR A RAMP DROPS over its length, at a Slope of 0..1.
	[[nodiscard]] float tiltOf(double slope) const;
	/// RAMP `level`'s OWN SLOPE: the knob's, or under Ramp Var its own (`marble::rampSlopeOf`, the engine's law).
	[[nodiscard]] double slopeAt(int level) const;
	/// HOW MUCH OF EACH OBSTACLE IS ON THE TRACK, the engine's law: the chosen kind's Amount, or under Twist each one's share.
	[[nodiscard]] std::array<float, fx::marble::kObstacles> obstacleAmounts() const;
	/// WHAT OF RAMP `level` IS DRAWN, as spans across the picture (0..1): the whole ramp, or the pieces between its gaps.
	struct Span {
		double from = 0.0;
		double to = 1.0;
	};
	[[nodiscard]] std::vector<Span> spansOf(int level) const;
	/// THE BUMPER AT RAMP `level`'s LOW END, its height in pixels (0: none).
	[[nodiscard]] float bumperHeight() const;
	/// A POINT ON RAMP `level`, `across` 0 (left) .. 1 (right) of the picture.
	[[nodiscard]] visage::Point onRamp(int level, double across) const;
	/// WHERE A MARBLE IS DRAWN: on ramp `level`, `along` it (the engine's x), `height` above it (0..1 of its fall).
	[[nodiscard]] visage::Point marbleAt(int level, double along, double height) const;
	/// THE HEIGHT HANDLE's y for a Height value (log2 seconds), and back; the Slope handle's for a Slope 0..1, and back.
	[[nodiscard]] float heightY(double heightLog2) const;
	[[nodiscard]] double heightOf(float y) const;
	[[nodiscard]] float slopeY(double slope) const;
	[[nodiscard]] double slopeOf(float y) const;
	[[nodiscard]] visage::Point handleCentre(int which) const;
	/// Whether a handle is drawn and takes presses: Height not while Sync is on.
	[[nodiscard]] bool handleShown(int which) const;
	/// WHICH HANDLE A PRESS AT `p` TAKES, or -1 (`ModHandle::nearest`).
	[[nodiscard]] int handleAt(visage::Point p) const;
	[[nodiscard]] std::string labelOf(int handle, bool withValue) const;

	//-- what the picture draws: the test seam ---------------------------------------------------------------//
	struct Marble {
		int level = -1;      ///< -1 none, kMaxLevels in the cup
		float along = 0.0f;
		float height = 0.0f;
	};
	struct Model {
		bool live = false;
		std::array<Marble, fx::marble::kSlots> marbles {};
		int clackAge = kClackLife; ///< refreshes since the last clack; kClackLife: none showing
	};
	static constexpr int kClackLife = 8;
	[[nodiscard]] const Model& modelForTest() const noexcept { return model_; }

private:
	[[nodiscard]] device::Modulatable& controlOf(int handle) const;
	[[nodiscard]] double slope() const;

	const backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	std::array<device::Modulatable*, kHandles> controls_ {};
	std::array<ModHandle, kHandles> mods_ {};
	int dragging_ = -1;
	bool hovering_ = false;
	int hovered_ = -1;
	bool gestureOpen_ = false;
	Model model_ {};
	int lastClackSeq_ = -1;
	Watch watch_;
	const ModState* watched_ = nullptr;
};

} // namespace feathers::ui
