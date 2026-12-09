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

#include "device/modulatable.h"
#include "dsp/fm_phase_warps.h"
#include "dsp/wavetable.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/tooltip.h"

#include <array>
#include <functional>
#include <string>
#include <vector>
#include <visage/ui.h>

namespace feathers::ui {

/// **THE FRAME OF A WAVETABLE AT ITS POSITION, AND THE PICTURE IS THE CONTROL**: one cycle of the two neighbouring frames crossfaded as the voice reads them, through the lane's phase warps; a mark along the foot says
/// where in the table that is, and a press or drag across the picture takes the mark (and Position) to the pointer. The mark is a modulation target (`ui::ModHandle`), as the wave picture's handles are.
class FmTablePicture : public visage::Frame, public TooltipSource {
public:
	/// `imported`: the device's imported table or null, asked at each draw (null: no such road, as for a built-in).
	FmTablePicture(device::Modulatable& table, device::Modulatable& position, Notifier* notifier = nullptr, std::function<const TableSet*()> imported = {});
	/// WHAT IS WRITTEN WHERE THERE IS NO TABLE TO DRAW, and what hovering then says; and whether a hand moves Position.
	void setState(std::string empty, std::string why, bool movable);

	const char* tooltipAt(visage::Point) const override { return why_.empty() ? tooltipOf(&position_) : why_.c_str(); }
	void offeredControls(std::vector<Offered>& out) const override { out.push_back({ &position_, Road::Gesture }); }
	void draw(visage::Canvas& canvas) override;
	void setWarps(const std::array<fmwarp::Prepared, 2>& warps) noexcept { warps_ = warps; }
	/// REPAINT IF THE TABLE, THE POSITION, A WARP OR THE MARK'S MODULATION MOVED since the last call; whether it did.
	bool refresh();

	/// Whether there is a table to draw: a built-in, or an imported one.
	[[nodiscard]] bool drawable() const { return shown() != nullptr; }
	[[nodiscard]] const std::string& emptyTextForTest() const noexcept { return empty_; }
	/// Two cycles across `count` points; empty when there is nothing to draw.
	[[nodiscard]] std::vector<float> samplesForTest(int count) const;
	[[nodiscard]] static double valueAt(float x, float width) noexcept;
	[[nodiscard]] float markX() const { return xOf(position_.value()); }
	[[nodiscard]] float markY() const;
	[[nodiscard]] ModHandlePlan modPlanForTest() const { return mod_.plan(); }

	static constexpr float kMargin = 8.0f;

private:
	[[nodiscard]] const TableSet* shown() const;
	[[nodiscard]] float xOf(double value) const;
	[[nodiscard]] std::array<float, 8> signature() const;
	void down(const visage::MouseEvent& e);
	void take(visage::Point at);
	void sayAmount() const;

	device::Modulatable& table_;
	device::Modulatable& position_;
	Notifier* notifier_ = nullptr;
	ModHandle mod_ {};
	std::array<fmwarp::Prepared, 2> warps_ {};
	std::array<fmwarp::Prepared, 2> drawnWarps_ {};
	std::array<float, 8> drawn_ {};
	std::function<const TableSet*()> imported_;
	std::string empty_;
	std::string why_;
	uint64_t drawnSerial_ = 0;
	bool movable_ = true;
	bool held_ = false;
	bool routing_ = false;
};

/// THE CARD'S "Import" CHIP: a press asks for a WAV file.
class FmImportChip : public visage::Frame, public TooltipSource {
public:
	explicit FmImportChip(std::function<void()> press);
	void setAvailable(bool available) {
		available_ = available;
		redraw();
	}
	[[nodiscard]] bool available() const noexcept { return available_; }
	const char* tooltipAt(visage::Point) const override;
	void offeredControls(std::vector<Offered>&) const override {}
	void draw(visage::Canvas& canvas) override;
	static constexpr float kWidth = 50.0f;

private:
	std::function<void()> press_;
	bool available_ = true;
};

} // namespace feathers::ui
