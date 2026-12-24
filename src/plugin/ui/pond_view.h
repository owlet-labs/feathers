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
#include "fx/pond/pond_types.h"
#include "plugin/ui/frame_watchers.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>
#include <string>
#include <vector>

// THE POND — Pond's hero, on its card and in its window alike: the water as the engine's modes say it moves, the shore
// as Shore and Length draw it, and the stone and the two floats as handles on it.
//
//   ┌──────────────────────────┐   THE WATER: every mode's amplitude as the engine publishes it, summed over the
//   │ ░▒▓▒░  ░▒░   ● stone     │   modes' own shapes (`pond::shapeOf`) — the picture is the sound's modes, not a
//   │   ░▒▓▒░      ○ landing   │   drawing of waves. Each mode's visual phase turns at a rate that follows its pitch
//   │ ◁ L    ░▒▓▓▒░     R ▷    │   (slowed far down), so Ice's high modes shimmer and Skin rolls.
//   │   ░▒░       ░▒▓▒░        │   THE STONE ● (Stone X, Y) — where the sound lands; a hit sends a ring out from where
//   └──────────────────────────┘   it last landed (○, Throw moves it). THE FLOATS (Left, Right X, Y) — where each ear
//                                   listens; with Bob up a small dot shows where the float has drifted to.
//
// A Square pond is drawn at its own aspect (Length stretches it into a canal), a Round one as a disc, the unit square
// mapped onto it as the engine maps it (`pond::discPoint`). Every handle is a two-axis `ModHandle`: dragged it edits
// both its controls' bases, armed it routes a source to the axis the press is nearer, right-clicked on a route it opens
// the sources menu — so no knob need stand beside it.

namespace feathers::ui {

class PondView final : public visage::Frame, public TooltipSource {
public:
	PondView(const backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& stoneX,
	         device::Modulatable& stoneY, device::Modulatable& leftX, device::Modulatable& leftY,
	         device::Modulatable& rightX, device::Modulatable& rightY);

	/// READ THE LATEST READINGS AND TURN THE WATER ONE FRAME. Answers whether anything drawn moved.
	bool refresh();
	void draw(visage::Canvas& canvas) override;

	void offeredControls(std::vector<Offered>& out) const override;
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;

	static constexpr float kHandleRadius = 5.0f;
	/// THE WATER'S GRID: one cell every kCellPixels, so the window's larger pond is drawn as finely as the card's.
	static constexpr float kCellPixels = 5.0f;
	/// HOW FAST THE WATER TURNS: the lowest mode's visual rate per refresh, in turns; a mode's own is this times the
	/// root of its pitch over the lowest's.
	static constexpr float kTurnsPerRefresh = 0.02f;
	/// A HIT'S RING lives this many refreshes.
	static constexpr int kRingLife = 14;

	enum Handle : int { Stone, Left, Right, kHandles };

	//-- geometry, in the view's own coordinates, shared by the drawing, the hit tests and the cases ------------//
	[[nodiscard]] visage::Bounds plotBounds() const;
	/// THE POND'S OWN RECTANGLE (Square: at its aspect; Round: the disc's square), inside the plot.
	[[nodiscard]] visage::Bounds pondBounds() const;
	/// A POINT ON THE POND, (u, v) in 0..1 (v up), to the view, and back (clamped into the pond).
	[[nodiscard]] visage::Point screenOf(double u, double v) const;
	[[nodiscard]] fx::pond::Point unitOf(visage::Point p) const;
	[[nodiscard]] visage::Point handleCentre(int which) const;
	/// WHICH HANDLE A PRESS AT `p` TAKES, or -1 (`ModHandle::nearest`).
	[[nodiscard]] int handleAt(visage::Point p) const;
	[[nodiscard]] std::string labelOf(int handle, bool withValue) const;

	/// **THE PICTURE WATCHES THE MODULATION STATE**, as every knob and box does (`OwlttGraph::refreshWatch`'s shape): arming or
	/// disarming a source notifies the state's watchers, and a frame that is not one repaints only when something else asks — so
	/// the handles' halo waited for a mouse move. Found through the nest-aware `routingStateOf` of the handles' own controls;
	/// the card and the window call it once they have handed those controls the state, and `draw` again (a state installed
	/// after that is found there).
	void refreshWatch();

	//-- what the picture draws: the test seam ---------------------------------------------------------------//
	struct Model {
		bool live = false;                                   ///< readings arrived
		std::array<float, fx::pond::kModes> amplitude {};    ///< every mode as heard
		std::array<float, fx::pond::kModes> phase {};        ///< every mode's visual phase, turns
		fx::pond::Point landing {};                          ///< where the stone last landed
		fx::pond::Point leftAt {};                           ///< where the floats are, Bob included
		fx::pond::Point rightAt {};
		int ringAge = kRingLife;                             ///< refreshes since the last hit; kRingLife: no ring
	};
	[[nodiscard]] const Model& modelForTest() const noexcept { return model_; }
	/// WHAT A HANDLE'S MODULATION WILL PAINT (`ModHandle::plan`): the halo, each axis's stroke and dot.
	[[nodiscard]] ModHandlePlan modPlanOf(int handle) const { return mods_[static_cast<size_t>(handle)].plan(); }

private:
	[[nodiscard]] device::Modulatable& xOf(int handle) const;
	[[nodiscard]] device::Modulatable& yOf(int handle) const;
	[[nodiscard]] fx::pond::Shore shore() const;
	[[nodiscard]] double aspect() const;
	void rebuildBasis();

	const backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	std::array<device::Modulatable*, 6> controls_ {}; ///< stone x y, left x y, right x y
	std::array<ModHandle, kHandles> mods_ {};
	Watch watch_;
	const ModState* watched_ = nullptr;
	int dragging_ = -1;
	bool hovering_ = false;
	int hovered_ = -1;
	bool gestureOpen_ = false;
	Model model_ {};
	int lastHitSeq_ = -1;
	float scale_ = 1.0e-4f; ///< the display's running peak, so a quiet pond is drawn as visibly as a loud one

	// THE BASIS: every mode's shape at every cell, rebuilt when the shore, its length or the view's size change.
	struct BasisKey {
		int shore = -1;
		float length = -1.0f;
		int cols = 0;
		int rows = 0;
		friend bool operator==(const BasisKey&, const BasisKey&) = default;
	};
	BasisKey basisKey_ {};
	std::vector<float> basis_;   ///< [mode * cells + cell]
	std::vector<uint8_t> inside_; ///< [cell]: in the pond (a Round pond's corners are not)
};

} // namespace feathers::ui
