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
#include "plugin/ui/widget_registry.h"

#include <array>
#include <memory>
#include <vector>
#include <visage/ui.h>

// THE FM ENGINE'S STAGE: four panels in place of the terrain, because the engine has no terrain and no puck. Osc A and Osc B (the four shape knobs, coarse, fine,
// level and start phase, with the wave they make drawn above them), Noise and Sub, and the routing into A with the master and the width.
//
// EVERY CONTROL HERE IS A REAL PARAMETER THE ENGINE READS (the honesty rule), and every parameter the engine has is here once: `paramsForTest` lists them
// and the stage's case compares that list with the table's. It is shown in place of Explore's stage while the engine is FM, and owns the same rectangle.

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

class FmStage : public visage::Frame {
public:
	FmStage(ParamBridge& bridge, WidgetRegistry& registry, Notifier* notifier = nullptr);
	~FmStage() override;

	void draw(visage::Canvas& canvas) override;
	void resized() override;

	/// Hand the panel's state to every knob, as the footer's row does.
	void setModulation(ModState* state, EditHistory* history);
	/// Once a frame from the editor's tick (nothing here moves by itself; the waves repaint through their watches).
	void update() {}

	/// TEST ONLY: every parameter a control on this stage is bound to, in the order they sit.
	[[nodiscard]] const std::vector<ParamId>& paramsForTest() const noexcept { return params_; }
	/// TEST ONLY: the controls' rectangles in the stage's own coordinates, in the same order.
	[[nodiscard]] std::vector<visage::Bounds> controlBoundsForTest() const;
	[[nodiscard]] Knob* knobForTest(ParamId id) const;
	[[nodiscard]] const FmWavePicture& pictureForTest(int oscillator) const { return *pictures_[static_cast<size_t>(oscillator)]; }

	static constexpr float kPad = 14.0f;
	static constexpr float kGap = 12.0f;
	static constexpr float kFace = 38.0f;
	static constexpr float kCompactFace = 26.0f;
	static constexpr float kCompactPad = 8.0f;
	static constexpr float kCompactTitle = 18.0f;
	/// What the stage rail's collapse corner takes of the stage's top right.
	static constexpr float kCornerKeepOut = 26.0f;

private:
	struct Panel {
		const char* title;
		visage::Bounds bounds; ///< set by resized
	};
	Knob* addKnob(ParamId id, const char* label);
	void layoutKnobRow(const visage::Bounds& panel, float top, std::vector<visage::Frame*> cells, float pad);

	ParamBridge& bridge_;
	WidgetRegistry& registry_;
	Notifier* notifier_;
	std::vector<std::unique_ptr<Knob>> knobs_;
	std::unique_ptr<SegmentedControl> subOctave_;
	std::array<std::unique_ptr<FmWavePicture>, 2> pictures_;
	std::vector<ParamId> params_;
	bool compact_ = false;
	size_t panelCount_ = 4;
	std::array<Panel, 4> panels_ { { { "Osc A", {} }, { "Osc B", {} }, { "Noise and Sub", {} }, { "Routing and mix", {} } } };
	std::array<Knob*, 8> a_ {};
	std::array<Knob*, 8> b_ {};
	std::array<Knob*, 3> noiseSub_ {};
	std::array<Knob*, 7> routing_ {};
};

} // namespace feathers::ui
