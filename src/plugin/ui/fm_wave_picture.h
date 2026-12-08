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
 */

#pragma once

#include "device/modulatable.h"
#include "dsp/basic_shapes.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/tooltip.h"

#include <array>
#include <vector>
#include <visage/ui.h>

namespace feathers::ui {

/// THE WAVE OF A BASIC SHAPES SLOT: the mix of its four shape proportions, drawn as one cycle. It reads the four controls of the lane's FM Source (sine, triangle, saw, square) and is repainted by `refresh()`
/// when the mix has moved.
class FmWavePicture : public visage::Frame, public TooltipSource {
public:
	explicit FmWavePicture(std::array<device::Modulatable*, 4> shapes, Notifier* notifier = nullptr);
	/// THE HOVER SAYS WHAT THE HANDLE UNDER THE POINTER IS (its quarter's shape control's declared tooltip), and the picture offers the four controls it drives (the window-superset guard sees them through this).
	const char* tooltipAt(visage::Point local) const override { return tooltipOf(shapes_[static_cast<size_t>(handleAt(local.x, width()))]); }
	void offeredControls(std::vector<Offered>& out) const override {
		for (device::Modulatable* shape : shapes_) {
			if (shape != nullptr) {
				out.push_back({ shape, Road::Gesture }); // a handle on the plot, a gesture on the control (as Pattern's puck): the plot draws no glow ring of its own
			}
		}
	}
	void draw(visage::Canvas& canvas) override;
	/// REPAINT IF THE MIX MOVED since the last call; whether it did.
	bool refresh();
	/// **THE PICTURE IS THE CONTROL**: four handles stand on the plot, one in each quarter of its width (Sine, Triangle, Saw, Square), each as high as its proportion; a press in a quarter takes that quarter's handle
	/// to the pointer's height and a drag moves it, as one gesture on the source's own control (so it undoes, modulates and shows in the device's window as any control does).
	[[nodiscard]] static int handleAt(float x, float width) noexcept;
	[[nodiscard]] static double valueAt(float y, float height) noexcept;
	/// WHERE A HANDLE STANDS, in the picture's own pixels.
	[[nodiscard]] visage::Point handlePosition(int handle) const;
	[[nodiscard]] int heldForTest() const noexcept { return held_; }

	[[nodiscard]] std::vector<float> samplesForTest(int count) const;

private:
	[[nodiscard]] ShapesMix mix() const;
	void grab(visage::Point at);
	void drag(visage::Point at);
	void release();
	std::array<device::Modulatable*, 4> shapes_;
	ShapesMix drawn_ {};
	Notifier* notifier_ = nullptr;
	int held_ = -1;
};

} // namespace feathers::ui