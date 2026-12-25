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
#include "fx/candle/candle_types.h"
#include "plugin/ui/frame_watchers.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// THE CANDLE — Candle's hero, on its card and in its window alike: the candle seen from the side as a wireframe
// cylinder, drawn from the engine's readings (`candle::Reading`), with the flame and the pool as handles on it.
//
//         ◆  HEAT                THE FLAME: nested outline teardrops above the top ring, as tall as Heat, flickering with
//        ( )                     the engine's flame. Its tip is Heat's handle: up is hotter.
//   10k ┤ (‿‿‿)  ← pale gold     THE RINGS: one ellipse per `kRings` band, even in log frequency from kRingLowHz (the
//       ┤ ( ‿ )                  base) to kRingHighHz (the top), so height is pitch and the left axis's ticks read it;
//    1k ┤ (‿‿‿)  ┊ drip          the back half dashed and dim, the front half bright, each as bright as its band is loud,
//       ┤ ( ‿ )  ◇               coloured on a warm ramp from deep rose at the base to pale gold at the top. Meridians
//   100 ┤ (‿‿‿)                  join them with a dot at each vertex. DRIPS: a streak with a diamond tip down the front
//     ((( ═══ )))  ◆ POOL        for each band's running share. BLOBS in flight: wire spheres with a dotted trail.
//                                THE POOL: concentric wire ellipses at Pool's height on the same axis (at the base, Off),
//                                turning like a record with the engine's turn — a groove marker, and every splat's flecks
//                                as marks that ride round with it and fade. Its right edge is Pool's handle: up is higher.
//
// IN STOP the picture is the tape stop: the rings grouped into `kStopBands` bands (split at `kStopSplitHz`), each with a
// bar for its speed (`Reading::StopSpeeds`). The pool is not drawn, and neither handle is drawn or takes a press: Heat's
// and Pool's gates are Freeze and Melt (the honesty rule; Stop Time, a box, sets the stop). The flame still burns.
//
// Both handles are one-axis `ModHandle`s along y: dragged they edit their control's base, armed they route a source,
// right-clicked on a route they open the sources menu.

namespace feathers::ui {

class CandleView final : public visage::Frame, public TooltipSource {
public:
	CandleView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& heat,
	           device::Modulatable& pool);

	/// READ THE LATEST READINGS. Answers whether anything drawn moved.
	bool refresh();
	/// **THE PICTURE WATCHES THE MODULATION STATE** (`MarbleView::refreshWatch`'s shape): an arm or disarm repaints it.
	void refreshWatch();
	/// WHAT A HANDLE'S MODULATION WILL PAINT (`ModHandle::plan`).
	[[nodiscard]] ModHandlePlan modPlanOf(int handle) const { return mods_[static_cast<size_t>(handle)].plan(); }
	void draw(visage::Canvas& canvas) override;

	void offeredControls(std::vector<Offered>& out) const override;
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;

	static constexpr float kHandleRadius = 5.0f;
	/// THE FREQUENCY AXIS's column on the left: its labels and ticks.
	static constexpr float kAxisWidth = 22.0f;
	/// THE FLAME's ZONE above the top ring, as a share of the plot's height: where Heat's handle travels.
	static constexpr float kFlameShare = 0.22f;
	/// THE POOL's widest ellipse, as a multiple of the candle's radius.
	static constexpr float kPoolSpread = 1.75f;
	/// A RING's ELLIPSE, its height as a share of its width (the view's tilt).
	static constexpr float kTilt = 0.16f;
	static constexpr float kBlobRadius = 3.5f;
	/// A SPLAT's MARKS on the pool: how many are kept, and for how many refreshes each one fades.
	static constexpr int kMarks = 24;
	static constexpr int kMarkLife = 90;

	enum Handle : int { Heat, Pool, kHandles };

	//-- geometry, in the view's own coordinates, shared by the drawing, the hit tests and the cases ------------//
	[[nodiscard]] visage::Bounds plotBounds() const;
	/// THE AXIS LINE's x (the ticks stand left of it).
	[[nodiscard]] float axisX() const;
	/// THE CANDLE's CENTRE LINE, its radius (half its width) and its rings' half-height.
	[[nodiscard]] float centreX() const;
	[[nodiscard]] float radiusX() const;
	[[nodiscard]] float radiusY() const;
	/// THE FREQUENCY AXIS's ENDS: kRingHighHz at the top, kRingLowHz at the base.
	[[nodiscard]] float cylinderTop() const;
	[[nodiscard]] float cylinderBottom() const;
	/// A FREQUENCY's HEIGHT on the axis, log from kRingLowHz (the base) to kRingHighHz (the top), and back.
	[[nodiscard]] float yOfHz(double hz) const;
	[[nodiscard]] double hzOf(float y) const;
	/// RING `r`'s CENTRE FREQUENCY (the middle of its band, in log) and its height.
	[[nodiscard]] static double ringHz(int r);
	[[nodiscard]] float ringY(int r) const;
	/// THE RING A HEIGHT IS IN (clamped to the candle).
	[[nodiscard]] int ringAtY(float y) const;
	/// THE WARM RAMP: deep rose at 0 (the base), through orange and peach, to pale gold at 1 (the top).
	[[nodiscard]] static uint32_t warmAt(float t);
	[[nodiscard]] static uint32_t ringColour(int r);
	/// WHICH STOP BAND ring `r` is in: the splits at kStopSplitHz below its centre.
	[[nodiscard]] static int stopBandOf(int r);
	/// HEAT's HANDLE y for a Heat of 0..1, and back: up is hotter.
	[[nodiscard]] float heatY(double heat) const;
	[[nodiscard]] double heatOf(float y) const;
	/// POOL's HANDLE y for a Pool (log2 Hz), on the frequency axis, and back: at the bottom of its range, the base.
	[[nodiscard]] float poolY(double poolLog2) const;
	[[nodiscard]] double poolOf(float y) const;
	/// THE POOL's widest ellipse's half-width.
	[[nodiscard]] float poolRadiusX() const;
	[[nodiscard]] visage::Point handleCentre(int which) const;
	/// Whether a handle is drawn and takes presses: each only while its control's gate (Freeze, Melt) is open.
	[[nodiscard]] bool handleShown(int which) const;
	/// WHICH HANDLE A PRESS AT `p` TAKES, or -1 (`ModHandle::nearest`).
	[[nodiscard]] int handleAt(visage::Point p) const;
	[[nodiscard]] std::string labelOf(int handle, bool withValue) const;
	/// WHETHER THE WICK IS STOP: the tape-stop picture.
	[[nodiscard]] bool stopping() const;
	/// WHERE A MARK AT `place` (0..1 of a turn) ON THE POOL IS DRAWN NOW: at place + turn round the pool's middle ellipse.
	[[nodiscard]] visage::Point markAt(double place) const;

	//-- what the picture draws: the test seam ---------------------------------------------------------------//
	struct Blob {
		float height = -1.0f; ///< on the rings' scale, 0..1; -1 none
		float side = 0.0f;    ///< -1 left .. 1 right
	};
	struct Mark {
		float place = 0.0f; ///< 0..1 of a turn, where it landed on the pool
		float level = 0.0f; ///< 0..1, the droplet's level when it landed
		int age = kMarkLife; ///< refreshes since it landed; kMarkLife: gone
	};
	/// THE WAX's HISTORY round the candle: kWaxColumns columns fixed on its surface, column c centred at 2 pi c /
	/// kWaxColumns radians of it. Each refresh writes every ring's level into the column nearest the viewer (drawn at pi/2),
	/// and the candle carries it round, keeping kWaxKeep of it a whole turn of the candle.
	static constexpr int kWaxColumns = 48;
	static constexpr float kWaxKeep = 0.25f;
	struct Model {
		bool live = false;
		float flame = 0.0f;
		float turn = 0.0f;
		float poolShift = 0.0f; ///< octaves the pool sits from Pool's own place (Track and a note)
		float spin = 0.0f; ///< the candle's own angle, radians in [0, 2 pi): the turn unwrapped, never reset
		std::array<std::array<float, kWaxColumns>, fx::candle::kRings> wax {}; ///< 0..1 by ring, then column
		std::array<float, fx::candle::kRings> rings {};
		std::array<float, fx::candle::kRings> running {};
		std::array<float, fx::candle::kRings> fall {}; ///< octaves a second each ring's running wax falls
		float smoke = 0.0f;
		std::array<Blob, fx::candle::kShownBlobs> blobs {};
		std::array<float, fx::candle::kStopBands> stopSpeeds {};
		std::array<Mark, kMarks> marks {};
	};
	[[nodiscard]] const Model& modelForTest() const noexcept { return model_; }
	/// THE COLUMN NEAREST THE VIEWER: the one at surface angle pi/2 - spin.
	[[nodiscard]] int frontColumn() const noexcept;

	//-- the motion: drips, wisps and ripples the picture runs between readings ----------------------------------//
	/// A DRIP IN FLIGHT: born where a ring's wax is running, it falls at the engine's own speed for the ring it is
	/// passing (`Reading::Fall`), and lands on the pool with a ripple or falls off the base.
	struct Drip {
		bool on = false;
		float angle = 0.0f; ///< round the candle, radians, as it was when born (the candle turns under it)
		float y = 0.0f;     ///< its tip's height, the view's px
		float age = 0.0f;   ///< seconds
		float still = 0.0f; ///< seconds it has not moved (pooled wax): it fades
		int ring = 0;       ///< where it was born, for its colour
		std::array<float, 6> trail {};
	};
	struct Wisp {
		bool on = false;
		float x = 0.0f;
		float y = 0.0f;
		float age = 0.0f;
		float phase = 0.0f;
	};
	struct Ripple {
		bool on = false;
		float x = 0.0f;     ///< where it landed, the view's px (on the pool just outside the candle's wall)
		float age = 0.0f;
		float angle = 0.0f; ///< round the candle, as drawn when it landed: its depth
		int ring = 0;       ///< the drip's ring, for its colour
	};
	static constexpr int kDrips = 40;
	static constexpr int kWisps = 14;
	static constexpr int kRipples = 8;
	static constexpr float kDripsPerSecond = 3.0f;  ///< a fully running, full-level ring's drips a second
	static constexpr float kWispsPerSecond = 8.0f;  ///< at full smoke
	static constexpr float kWispSeconds = 1.6f;
	static constexpr float kRippleSeconds = 0.9f;
	static constexpr float kRotationTurns = 0.25f;  ///< the wireframe turns a quarter turn per turn of the record
	/// ONE STEP OF THE MOTION, `dt` seconds (the refresh measures it; a case drives it).
	void stepMotion(float dt);
	/// THE PX A DRIP FALLS FOR AN OCTAVE: the rings' spacing in px, times the rings an octave.
	[[nodiscard]] float pxPerOctave() const;
	[[nodiscard]] const std::array<Drip, kDrips>& dripsForTest() const noexcept { return drips_; }
	[[nodiscard]] const std::array<Ripple, kRipples>& ripplesForTest() const noexcept { return ripples_; }
	[[nodiscard]] const std::array<Wisp, kWisps>& wispsForTest() const noexcept { return wisps_; }
	/// FOR A CASE: a drip placed by hand, and the motion's random draws reseeded.
	void placeDripForTest(int ring, float y) noexcept;
	void seedMotionForTest(uint32_t seed) noexcept { motionRng_ = seed | 1u; }

private:
	[[nodiscard]] device::Modulatable& controlOf(int handle) const;
	[[nodiscard]] float fieldOf(fx::candle::Param p) const;
	void drawAxis(visage::Canvas& canvas) const;
	void drawRings(visage::Canvas& canvas) const;
	void drawDrips(visage::Canvas& canvas) const;
	void drawStop(visage::Canvas& canvas) const;
	void drawPool(visage::Canvas& canvas) const;
	void drawBlobs(visage::Canvas& canvas) const;
	void drawFlame(visage::Canvas& canvas) const;
	void drawWisps(visage::Canvas& canvas) const;
	void drawRipples(visage::Canvas& canvas) const;
	[[nodiscard]] float motionUnit() noexcept;
	[[nodiscard]] float rotation() const;

	const backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	std::array<device::Modulatable*, kHandles> controls_ {};
	std::array<ModHandle, kHandles> mods_ {};
	int dragging_ = -1;
	bool hovering_ = false;
	int hovered_ = -1;
	bool gestureOpen_ = false;
	Model model_ {};
	int lastSplatSeq_ = -1;
	size_t nextMark_ = 0;
	std::array<Drip, kDrips> drips_ {};
	std::array<Wisp, kWisps> wisps_ {};
	std::array<Ripple, kRipples> ripples_ {};
	uint32_t motionRng_ = 0x9e3779b9u;
	double lastStep_ = -1.0;  ///< the clock at the last refresh, seconds; -1 none yet
	float sway_ = 0.0f;       ///< the flame's own sway, radians
	bool reducedMotion_ = false;
	Watch watch_;
	const ModState* watched_ = nullptr;
};

} // namespace feathers::ui
