/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * Feathers is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "backplane/device_host.h"
#include "fx/chorus/chorus_types.h"
#include "plugin/ui/chorus_plot.h"
#include "plugin/ui/controls.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fader_pill.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/widget_registry.h"

#include <array>
#include <memory>
#include <vector>

// THE CHORUS'S CONTROLS AND ITS PICTURE, built once for either surface so the window is the card's superset by construction.
//
//   THE CARD — the picture (the taps and the mono fold), Mode and Voices on one row, Delay Depth Rate Width Mix as knobs, and under them Sync and the Mono safe pill.
//   THE WINDOW — the same widgets large, and the rest: Shape and Seed (Drift's wander), the ears' Offset, Feedback, and the wet's HP and LP.
//
// Every widget on the card is also in the window; `addressedParams` answers for the reachability guard. A control whose gate is closed is drawn disabled (Voices
// outside Ensemble, Rate under a tempo division, Width / Offset / Mono safe in Wide, Seed outside Drift), never hidden: each is a real control of the device.

namespace feathers::ui {

class ChorusFace {
public:
	enum class Surface { Card, Window };

	ChorusFace(Surface surface, backplane::DeviceHost& host, DeviceInstanceId id, WidgetRegistry& registry, Notifier* notifier, visage::Frame& parent);

	[[nodiscard]] Surface surface() const noexcept { return surface_; }
	[[nodiscard]] DeviceControl& control(fx::chorus::Param p) const;
	void setModulation(ModState* mod, EditHistory* history);

	static constexpr float kRowGap = 6.0f;
	static constexpr float kCellGap = 4.0f;
	static constexpr float kSegmentHeight = 18.0f;
	static constexpr float kPillHeight = 20.0f;
	static constexpr float kPolyWidth = 52.0f;
	static constexpr float kCardKnobDiameter = 28.0f;
	static constexpr float kCardKnobHeight = Knob::columnHeight(kCardKnobDiameter);
	static constexpr float kWindowKnobDiameter = 38.0f;
	static constexpr float kWindowKnobHeight = Knob::columnHeight(kWindowKnobDiameter);
	static constexpr float kCardPlotHeight = 142.0f;
	static constexpr float kWindowPlotMinHeight = 200.0f;

	/// THE CARD'S COLUMN, from `top` down, `width` wide from `left`. Returns the bottom of what it placed.
	float layOutCard(float left, float top, float width, bool visible);
	/// THE CARD'S CONTENT HEIGHT, the arithmetic `layOutCard` walks.
	[[nodiscard]] static float cardHeight();
	/// THE WINDOW'S, into `area`.
	void layOutWindow(visage::Bounds area);
	[[nodiscard]] static visage::Point windowMinimum();

	struct Changes {
		bool gates = false;
		bool picture = false;
		[[nodiscard]] bool any() const noexcept { return gates || picture; }
	};
	/// WHAT CHANGED SINCE THE LAST CALL: a gate (a control's enable), the picture.
	Changes refresh();

	/// IS `p` LIVE RIGHT NOW: its gate against the gate control's stored value.
	[[nodiscard]] bool isLive(fx::chorus::Param p) const;
	[[nodiscard]] fx::chorus::Retrig currentRetrig() const;
	/// RATE IS READ UNLESS A TEMPO DIVISION REPLACES IT OR THE SWEEP IS HELD (Retrig Off); SYNC UNLESS IT IS HELD.
	[[nodiscard]] bool rateLive() const;
	[[nodiscard]] bool syncLive() const;

	//-- test seams ---------------------------------------------------------------------------------//
	[[nodiscard]] std::vector<fx::chorus::Param> addressedParams() const;
	[[nodiscard]] visage::Frame* widgetFor(fx::chorus::Param p) const;
	[[nodiscard]] ChorusPlot& plot() const { return *plot_; }
	[[nodiscard]] SegmentedControl& modeControl() const { return *mode_; }
	[[nodiscard]] SegmentedControl& voicesControl() const { return *voices_; }
	[[nodiscard]] FaderPill& monoSafePill() const { return *monoSafe_; }
	[[nodiscard]] ValueBox& syncBox() const { return *sync_; }
	[[nodiscard]] ValueBox& retrigBox() const { return *retrig_; }
	[[nodiscard]] SwitchChip& polyChip() const { return *poly_; }

private:
	void addKnob(fx::chorus::Param p, const char* caption, float diameter, Notifier* notifier, visage::Frame& parent);
	[[nodiscard]] Knob* knobFor(fx::chorus::Param p) const;
	void applyGates();
	/// A ROW OF `n` EQUAL CELLS from `left`, `width` wide: the cell's x.
	static void placeKnobs(const std::vector<Knob*>& knobs, float left, float y, float width, float height, bool visible);

	Surface surface_;
	backplane::DeviceHost& host_;
	DeviceInstanceId device_ = kNoInstance;
	ModState* mod_ = nullptr;
	EditHistory* history_ = nullptr;

	mutable std::array<std::unique_ptr<DeviceControl>, fx::chorus::kParamCount> controls_ {};
	std::unique_ptr<ChorusPlot> plot_;
	std::unique_ptr<SegmentedControl> mode_;
	std::unique_ptr<SegmentedControl> voices_;
	std::unique_ptr<SegmentedControl> shape_;
	std::unique_ptr<ValueBox> sync_;
	std::unique_ptr<ValueBox> retrig_;
	std::unique_ptr<ValueBox> seed_;
	std::unique_ptr<FaderPill> monoSafe_;
	std::unique_ptr<SwitchChip> poly_;
	struct KnobSlot {
		fx::chorus::Param param;
		std::unique_ptr<Knob> knob;
	};
	std::vector<KnobSlot> knobs_;

	int drawnMode_ = -1;
	int drawnSync_ = -1;
	int drawnShape_ = -1;
	int drawnRetrig_ = -1;
};

} // namespace feathers::ui
