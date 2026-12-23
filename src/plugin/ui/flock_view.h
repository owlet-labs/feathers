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
#include "fx/murmuration/murmuration_types.h"
#include "plugin/ui/frame_watchers.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>
#include <string>
#include <vector>

// THE FLOCK — Murmuration's hero, on its card and in its window alike: the birds as the engine publishes them, and the
// three controls that say what the picture's space MEANS as handles on it.
//
//   ┌────────────▲────────────┐   each bird a dot: across = pan, up = pitch, far in depth smaller and dimmer, with a
//   │   · ·   ╭──○──╮  ·      │   short fading trail, in the ink colour (the handles are the value and accent colours,
//   │         │     │         │   so a bird is never mistaken for one); the sky flashes when the predator strikes.
//   ◀  ·  ·   │  +  │    ·    ▶   WINGSPAN — ◀ ▶ on two faint verticals: how far across the flock pans.
//   │    ·    ╰─────╯  ·      │   ALTITUDE — ▲ ▼ on two faint horizontals: how far up and down it pitches (Grains only).
//   └────────────▼────────────┘   REACTION — the circle round home: roughly how far a hit throws the birds; its handle ○.
//
// Every handle is a `ModHandle`: dragged it edits the control's base, armed it routes a source, right-clicked on a route
// it opens the sources menu — the knob's whole road, so no knob need stand beside it. The picture reaches those three
// controls by gesture and nothing else.

namespace feathers::ui {

class FlockView final : public visage::Frame, public TooltipSource {
public:
	FlockView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& wingspan,
	          device::Modulatable& altitude, device::Modulatable& reaction);

	/// READ THE LATEST READINGS. Answers whether anything drawn moved (`updateContent`'s contract).
	bool refresh();
	void draw(visage::Canvas& canvas) override;

	/// ALTITUDE MEANS NOTHING IN TAPS, so its handles are not drawn and cannot be grabbed there (the honesty rule).
	void setAltitudeLive(bool live);

	void offeredControls(std::vector<Offered>& out) const override;
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;

	/// HOW MANY REFRESHES A TRAIL REMEMBERS, and how fast a hit's flash fades per refresh.
	static constexpr size_t kTrail = 6;
	static constexpr float kFlashDecay = 0.8f;
	static constexpr float kHandleRadius = 4.5f;

	/// WHAT THE PICTURE DRAWS — the test seam: the birds in the plot's own unit square (x right, y up, depth 0..1 with
	/// 0 the centre), each with its trail, and the flash's strength.
	struct Dot {
		float x = 0.5f;
		float y = 0.5f;
		float depth = 0.0f;
		float level = 1.0f; ///< the bird's level under Motion (Tremolo, Flutter): the dot pulses with it
	};
	struct Model {
		int birds = 0;
		std::array<std::array<Dot, kTrail>, fx::murmuration::kMaxBirds> trails {}; ///< [bird][age], age 0 the newest
		size_t filled = 0;
		float flash = 0.0f;
	};
	[[nodiscard]] const Model& modelForTest() const noexcept { return model_; }

	/// **THE PICTURE WATCHES THE MODULATION STATE**, as every knob and box does (`OwlttGraph::refreshWatch`'s shape): arming or
	/// disarming a source notifies the state's watchers, and a frame that is not one repaints only when something else asks — so
	/// the handles' halo waited for a mouse move. Found through the nest-aware `routingStateOf` of the handles' own controls;
	/// the card and the window call it once they have handed those controls the state, and `refresh`/`draw` again (a state
	/// installed after that is found there).
	void refreshWatch();

	//-- geometry, in the view's own coordinates, shared by the drawing, the hit tests and the cases ------------//
	enum Handle : int { WingspanRight, WingspanLeft, AltitudeTop, AltitudeBottom, ReactionRim, kHandles };
	[[nodiscard]] visage::Bounds plotBounds() const;
	[[nodiscard]] visage::Point handleCentre(int which) const;
	/// WHICH HANDLE A PRESS AT `p` TAKES, or -1: the nearest centre within its grab radius (`ModHandle::nearest`).
	[[nodiscard]] int handleAt(visage::Point p) const;
	[[nodiscard]] static Dot dotOf(float across, float height, float depth) noexcept;
	/// WHAT A HANDLE SAYS beside it while the picture is hovered: its name, and its value when it is the one under the
	/// pointer or in the hand — so the handles explain themselves even where a tooltip does not come up.
	[[nodiscard]] std::string labelOf(int handle, bool withValue) const;
	/// WHETHER A HANDLE IS THE ACTIVE ONE — under the pointer or in the hand, either of a mirrored pair counting.
	[[nodiscard]] bool isActive(int handle) const;
	[[nodiscard]] bool labelsShownForTest() const noexcept { return hovering_ || dragging_ >= 0; }
	/// WHAT A HANDLE'S MODULATION WILL PAINT (`ModHandle::plan`) — each handle its own, a mirrored pair's maps mirrored.
	[[nodiscard]] ModHandlePlan modPlanOf(int handle) const { return mods_[static_cast<size_t>(handle)].plan(); }

private:
	[[nodiscard]] device::Modulatable& controlOf(int handle) const;
	[[nodiscard]] size_t modOf(int handle) const; ///< which control a handle sets: 0 Wingspan, 1 Altitude, 2 Reaction
	[[nodiscard]] double valueAt(int handle, visage::Point p) const;
	[[nodiscard]] float halfWidth() const;
	[[nodiscard]] float halfHeight() const;
	[[nodiscard]] float reactionReach() const; ///< the circle's radius at full Reaction

	const backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	device::Modulatable& wingspan_;
	device::Modulatable& altitude_;
	device::Modulatable& reaction_;
	std::array<ModHandle, kHandles> mods_ {}; ///< one per handle, by `Handle`
	Watch watch_;
	const ModState* watched_ = nullptr;
	bool altitudeLive_ = true;
	int dragging_ = -1;
	bool hovering_ = false; ///< the pointer is over the picture: the handles say their names
	int hovered_ = -1;      ///< the handle under the pointer, which says its value too
	bool gestureOpen_ = false;
	Model model_ {};
	int lastHitSeq_ = -1;
};

} // namespace feathers::ui
