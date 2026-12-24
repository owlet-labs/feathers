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
#include "fx/featherverb/featherverb.h"
#include "plugin/ui/frame_watchers.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/tooltip.h"

#include <visage/ui.h>

#include <array>

// THE WET CLOUD — Featherverb's hero: what comes back, as points. Across: where it sits between left and right (the
// balance, scattered by the measured width). Up: frequency, log, 20 Hz to 20 kHz. Brightness and size: level, and the
// colour follows the brightness. While nothing plays it shows, faintly, what one click would give back at the current
// settings. The HIGH PASS (into the reverb) and LOW PASS (out of it) are lines on it, on the same frequency axis,
// each a `ModHandle`: dragged, armed and right-clicked as a knob is.

namespace feathers::ui {

class FeatherverbCloud final : public visage::Frame, public TooltipSource {
public:
	using Bands = std::array<fx::featherverb::CloudBand, fx::featherverb::kCloudBands>;
	enum Handle : int { HighPass, LowPass, kHandles };
	/// A wet band under this is silence to the eye: the cloud turns to the click's answer.
	static constexpr float kQuiet = 1.0e-3f;
	/// A band's level in dB at the dark end of the colours, and at the white end: a reverb's wet, split into bands,
	/// sits well under full scale.
	static constexpr float kFloorDb = -66.0f;
	static constexpr float kFullDb = -20.0f;
	/// The axis's room top and bottom, so a handle at the end of its travel is whole.
	static constexpr float kMargin = 7.0f;
	static constexpr int kPointsPerBand = 34;
	static constexpr float kGrab = 7.0f;

	FeatherverbCloud(backplane::DeviceHost& host, DeviceInstanceId device, device::Modulatable& highPass,
	                 device::Modulatable& lowPass);

	/// READ THE LATEST READINGS, and ask for more. Answers whether anything drawn moved.
	bool refresh();
	void refreshWatch();
	void draw(visage::Canvas& canvas) override;
	void offeredControls(std::vector<Offered>& out) const override;
	[[nodiscard]] const char* tooltipAt(visage::Point local) const override;

	/// Geometry, shared by the drawing, the hit test and the cases.
	[[nodiscard]] float yOfHz(double hz) const;
	[[nodiscard]] float handleY(int which) const;
	[[nodiscard]] int handleAt(visage::Point p) const;

	//-- what the picture draws: the test seam ----------------------------------------------------------//
	[[nodiscard]] bool idleForTest() const noexcept { return idle_; }
	[[nodiscard]] const Bands& shownForTest() const noexcept { return idle_ ? click_ : live_; }
	[[nodiscard]] ModHandlePlan modPlanOf(int handle) const { return mods_[static_cast<size_t>(handle)].plan(); }

private:
	[[nodiscard]] device::Modulatable& controlOf(int which) const { return *controls_[static_cast<size_t>(which)]; }
	[[nodiscard]] double valueAtY(float y) const;
	[[nodiscard]] visage::Point handleCentre(int which) const;
	[[nodiscard]] fx::featherverb::Settings settings() const;
	bool updateClick();

	backplane::DeviceHost& host_;
	DeviceInstanceId device_;
	std::array<device::Modulatable*, kHandles> controls_;
	std::array<ModHandle, kHandles> mods_ {};
	Bands live_ {};
	Bands click_ {};
	bool idle_ = true;
	fx::featherverb::Settings clickOf_ {};
	fx::featherverb::Settings pending_ {};
	bool clicked_ = false;
	std::array<double, kHandles> shownValues_ {};
	int dragging_ = -1;
	bool gestureOpen_ = false;
	Watch watch_;
	const ModState* watched_ = nullptr;
};

} // namespace feathers::ui
