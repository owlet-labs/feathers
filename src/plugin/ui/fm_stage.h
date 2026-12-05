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

#include "dsp/basic_shapes.h"
#include "plugin/gui_bridge.h"
#include "plugin/params.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/param_control.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <visage/ui.h>

// THE FM ENGINE'S STAGE: two slot CARDS side by side (stacked where the stage is narrow), a routing matrix and the master controls below. The engine has four general
// slots, A to D, each an Off, a Basic Shapes oscillator, a Noise or a Sub; a card shows one slot at a time, the left card A or C, the right B or D, chosen by its
// tab. Only the controls that belong to the slot's kind are shown (their values are kept when it changes kind). Below: the eighteen routing amounts (a slot is
// modulated by any later one, by FM, AM and ring), then Master, Width and Snap Ratios.
//
// EVERY CONTROL HERE IS A REAL PARAMETER THE ENGINE READS (the honesty rule), and every parameter the engine has is on the stage once: `paramsForTest` lists them
// and the stage's case compares that list with the table's; `visibleParamsForTest` is what a state of the tabs and kinds shows, and across the states it is all of
// them. A routing cell the engine zeroes (a slot that is Off, or FM into Noise) is greyed and refuses the hand. It is shown in place of Explore's stage while the
// engine is FM, and owns the same rectangle.

namespace feathers::ui {

/// ONE OSCILLATOR'S WAVE, as its four shape knobs mix it: two cycles from the band-limited ladders (the rest of the engine's own tables), the way the voice reads them.
class FmWavePicture : public visage::Frame {
public:
	FmWavePicture(ParamBridge& bridge, WidgetRegistry& registry, ParamId firstShape);
	void draw(visage::Canvas& canvas) override;

	/// TEST ONLY: the picture's samples as it would draw them, `count` points over two cycles.
	[[nodiscard]] std::vector<float> samplesForTest(int count) const;

private:
	[[nodiscard]] ShapesMix mix() const;
	ParamBridge& bridge_;
	ParamId first_;
	std::vector<Watch> watches_;
};

/// TWO TABS, a card's choice of which of its two slots it shows ("A" or "C"; "B" or "D"). Not a parameter: which slot a card looks at is the editor's.
class FmTabs : public visage::Frame {
public:
	FmTabs(const char* first, const char* second);
	void draw(visage::Canvas& canvas) override;
	void setSelected(int index);
	[[nodiscard]] int selected() const noexcept { return selected_; }
	[[nodiscard]] int tabAt(visage::Point position) const;
	void onChange(std::function<void(int)> callback) { changed_ = std::move(callback); }

private:
	std::array<const char*, 2> names_;
	int selected_ = 0;
	std::function<void(int)> changed_;
};

class FmStage : public visage::Frame {
public:
	FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier = nullptr);
	~FmStage() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;

	/// Hand the panel's state to every knob, as the footer's row does.
	void setModulation(ModState* state, EditHistory* history);
	/// Once a frame from the editor's tick: lays the cards out again when a slot's kind or a tab has changed (the waves repaint through their watches).
	void update();

	/// TEST ONLY: every parameter a control on this stage is bound to, in the order they were made (all of them, shown or not).
	[[nodiscard]] const std::vector<ParamId>& paramsForTest() const noexcept { return params_; }
	/// TEST ONLY: the parameters whose controls are shown right now, and their rectangles in the stage's own coordinates, in the same order.
	[[nodiscard]] std::vector<ParamId> visibleParamsForTest() const;
	[[nodiscard]] std::vector<visage::Bounds> visibleBoundsForTest() const;
	[[nodiscard]] Knob* knobForTest(ParamId id) const;
	/// TEST ONLY: the picture of slot `slot` (0 = A .. 3 = D).
	[[nodiscard]] const FmWavePicture& pictureForTest(int slot) const { return *pictures_[static_cast<size_t>(slot)]; }
	/// TEST ONLY: which tab a card shows (0: A or B, 1: C or D), and which slot that is.
	void selectTabForTest(int card, int tab);
	[[nodiscard]] int shownSlotForTest(int card) const noexcept { return card + 2 * tab_[static_cast<size_t>(card)]; }
	[[nodiscard]] bool compactForTest() const noexcept { return compact_; }
	/// TEST ONLY: whether a routing cell is live (the engine reads it), as the stage drew it: `to` the receiving slot, `from` the later source, `which` 0 FM, 1 AM, 2 ring.
	[[nodiscard]] bool routeLiveForTest(int to, int from, int which) const;
	[[nodiscard]] const FmTabs& tabsForTest(int card) const { return *tabs_[static_cast<size_t>(card)]; }

	static constexpr float kPad = 14.0f;
	static constexpr float kGap = 12.0f;
	static constexpr float kFace = 38.0f;
	static constexpr float kCompactFace = 26.0f;
	static constexpr float kCompactPad = 8.0f;
	/// What the stage rail's collapse corner takes of the stage's top right.
	static constexpr float kCornerKeepOut = 26.0f;

private:
	/// The nine knobs of a slot's superset, in order: the four shapes, coarse, fine, level, start phase, colour.
	static constexpr size_t kSlotKnobs = 9;
	struct Slot {
		ParamId kindId {};
		std::array<Knob*, kSlotKnobs> knob {};
		SegmentedControl* octave = nullptr;
		ValueBox* kind = nullptr;
	};
	struct Cell {
		Knob* knob = nullptr;
		int to = 0;
		int from = 0;
		int which = 0;
		const char* fullLabel = "";
		const char* shortLabel = "";
	};
	struct Caption {
		visage::Bounds under;
		std::string text;
	};

	Knob* addKnob(ParamId id, const std::string& label);
	SegmentedControl* addSegmented(ParamId id, std::span<const char* const> names);
	[[nodiscard]] int kindOf(int slot) const;
	[[nodiscard]] uint32_t signature() const;
	void layoutAll();
	void layoutCard(int card, const visage::Bounds& panel);
	void layoutMatrix(const visage::Bounds& panel);
	void place(visage::Frame* frame, float x, float y, float w, float h);

	ParamBridge& bridge_;
	WidgetRegistry& registry_;
	Notifier* notifier_;
	std::deque<std::string> labels_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	std::vector<std::unique_ptr<SegmentedControl>> segments_;
	std::vector<std::unique_ptr<ParamControl>> controls_;
	std::vector<std::unique_ptr<ValueBox>> boxes_;
	std::vector<Watch> watches_;
	std::array<std::unique_ptr<FmWavePicture>, 4> pictures_;
	std::array<std::unique_ptr<FmTabs>, 2> tabs_;
	std::vector<ParamId> params_;
	std::vector<visage::Frame*> frames_; ///< one per entry of `params_`
	std::array<Slot, 4> slot_ {};
	std::vector<Cell> cells_;
	Knob* master_ = nullptr;
	Knob* width_ = nullptr;
	SegmentedControl* snap_ = nullptr;
	std::array<int, 2> tab_ { 0, 0 };
	uint32_t laidSignature_ = ~0u;
	bool compact_ = false;
	std::array<visage::Bounds, 2> cardBounds_ {};
	visage::Bounds matrixBounds_ {};
	std::vector<Caption> captions_;
};

} // namespace feathers::ui
