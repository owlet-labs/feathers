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
#include "dsp/wavetable_first_harmonic.h"
#include "plugin/ui/fm_stack_depiction.h"
#include "plugin/ui/mod_handle.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/tooltip.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <visage/ui.h>

namespace feathers::ui {

/// **THE FRAME OF A WAVETABLE AT ITS POSITION, AND THE PICTURE IS THE CONTROL**: one cycle of the two neighbouring frames crossfaded as the voice reads them, through the lane's phase warps; a mark along the foot says
/// where in the table that is, and a press or drag across the picture takes the mark (and Position) to the pointer. The mark is a modulation target (`ui::ModHandle`), as the wave picture's handles are.
class FmTablePicture : public visage::Frame, public TooltipSource {
public:
	/// `imported`: the device's imported table or null, asked at each draw (null: no such road, as for a built-in).
	FmTablePicture(device::Modulatable& table, device::Modulatable& position, Notifier* notifier = nullptr, std::function<std::shared_ptr<const TableSet>()> imported = {});
	/// WHAT IS WRITTEN WHERE THERE IS NO TABLE TO DRAW, and what hovering then says; and whether a hand moves Position.
	void setState(std::string empty, std::string why, bool movable);

	const char* tooltipAt(visage::Point) const override { return why_.empty() ? tooltipOf(&position_) : why_.c_str(); }
	void offeredControls(std::vector<Offered>& out) const override { out.push_back({ &position_, Road::Gesture }); }
	void draw(visage::Canvas& canvas) override;
	void setWarps(const std::array<fmwarp::Prepared, 2>& warps) noexcept { warps_ = warps; }
	/// THE SLOT'S TWO TABLE SWITCHES, so the picture draws what the voice OUTPUTS: with Remove Fundamental each frame's first harmonic is taken out of what the table plays, read at the warped phase (the voice's own subtraction, so a frame that is a sine
	/// is flat under any warp); with Frame Normalize each frame is scaled by its levelling gain before the two are crossfaded.
	/// THE SLOT'S TWO WARPS AS THE FIRST-HARMONIC FUNCTION READS THEM (type, amount, variation), for Remove Fundamental after a warp.
	void setCycleWarps(const std::array<wavetable::CycleWarp, 2>& warps) noexcept { cycleWarps_ = warps; }
	/// THE OSCILLATOR'S STACK (parts and detune in cents): faint copies of the current section either side of it, none for one part (`StackDepiction`).
	void setStack(int parts, double detuneCents) noexcept {
		stackParts_ = parts;
		stackCents_ = detuneCents;
	}
	[[nodiscard]] size_t stackCopiesForTest() const { return StackDepiction::offsets(stackParts_, stackCents_).size(); }
	void setSwitches(bool removeFundamental, bool normalize) noexcept { removeFund_ = removeFundamental; normalize_ = normalize; }
	/// REPAINT IF THE TABLE, THE POSITION, A WARP OR THE MARK'S MODULATION MOVED since the last call; whether it did.
	bool refresh();

	/// Whether there is a table to draw: a built-in, or an imported one.
	[[nodiscard]] bool drawable() const { return shown() != nullptr; }
	[[nodiscard]] const std::string& emptyTextForTest() const noexcept { return empty_; }
	/// Two cycles across `count` points; empty when there is nothing to draw.
	[[nodiscard]] std::vector<float> samplesForTest(int count) const;

	/// **THE SURFACE**: what the picture draws, back to front. A `Frame` is the table read at Position `at` (its depth), one cycle over `points` points through the lane's warps, exactly as the voice reads it; the
	/// `Current` section is at Position, the `Moved` one where modulation has it now (only when it is away from Position). Empty when there is nothing to draw.
	enum class Kind { Frame, Current, Moved };
	struct Slice {
		Kind kind = Kind::Frame;
		float at = 0.0f; ///< the Position it is read at, 0 (front) to 1 (back)
		std::vector<float> y;
	};
	[[nodiscard]] std::vector<Slice> surface(int slices, int points) const;
	/// **WHERE THE GHOST SECTION STANDS** (the Position the voice reads now), or `here` when there is none. Modulation's number is the engine's, published once a block, so it LAGS a hand: while the hand holds Position, or when no route reaches it, that number
	/// is stale or unset and is not a place of its own — drawing it flashed a section (the user saw the last one) between the steps of a drag.
	[[nodiscard]] bool modulationReaches() const;
	[[nodiscard]] static double movedSection(double here, const ModHandlePlan& plan, bool reached, bool held) noexcept;
	/// How many frame sections a picture of this height draws for a table of `frames` frames: the table's own when it has few, else as many as the depth leaves room for (at least `kSliceStep` apart).
	[[nodiscard]] static int sliceCount(int frames, float height) noexcept;
	[[nodiscard]] static int pointCount(float width) noexcept;
	[[nodiscard]] static double valueAt(float x, float width) noexcept;
	[[nodiscard]] float markX() const { return xOf(position_.value()); }
	[[nodiscard]] float markY() const;
	[[nodiscard]] ModHandlePlan modPlanForTest() const { return mod_.plan(); }

	static constexpr float kMargin = 8.0f;
	static constexpr float kSliceStep = 2.5f;  ///< the least depth between two drawn sections, in pixels
	static constexpr int kMaxSlices = 32;      ///< `kMaxSlices` sections of at most `kMaxPoints` points: 4096 points a repaint, whatever the table's 256 frames
	static constexpr int kMaxPoints = 128;

private:
	[[nodiscard]] const TableSet* shown() const;
	/// The table read at Position `at` (0 to 1) through the warps: `count` points over `cycles` cycles, the last point at the cycle's end when `closed` (else one step short of it).
	[[nodiscard]] std::vector<float> sectionAt(double at, int count, double cycles, bool closed) const;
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
	std::array<wavetable::CycleWarp, 2> cycleWarps_ {};
	mutable wavetable::FirstHarmonicScratch scratch_; ///< the function's cosine and sine tables, built once, owned here so a draw allocates nothing (message thread only)
	bool removeFund_ = false, normalize_ = false, drawnRemoveFund_ = false, drawnNormalize_ = false;
	int stackParts_ = 1, drawnStackParts_ = 1;
	double stackCents_ = 0.0, drawnStackCents_ = 0.0;
	std::array<float, 8> drawn_ {};
	std::function<std::shared_ptr<const TableSet>()> imported_;
	mutable std::shared_ptr<const TableSet> keep_; ///< the imported set last shown, held so a draw reads a set a later import cannot free under it (message thread only)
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
