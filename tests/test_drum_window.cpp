/*
 * Copyright © 2026 Owlet Records
 *
 * This file is part of Feathers.
 *
 * Feathers is free software: you can redistribute it and/or modify it under the terms of the GNU
 * General Public License as published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even
 * the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with Feathers. If not, see
 * <https://www.gnu.org/licenses/>.
 */

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "fx/drum/drum.h"
#include "layout_check.h"
#include "persist_rig.h"
#include "plugin/gui.h"
#include "plugin/ui/drum_device_expanded.h"
#include "plugin/ui/widget_registry.h"

#include <algorithm>
#include <array>

// THE DRUM WINDOW: its layout in every state, the trait pills, and the terrain cluster and master strip.

namespace dd = feathers::fx::drumdevice;
using namespace feathers;

namespace {
struct Window {
	persist::Rig rig;
	ui::WidgetRegistry registry;
	std::unique_ptr<ui::DrumDeviceExpanded> win;
	Window() {
		rig.seat(dd::kTraits.tag);
		rig.block();
		win = std::make_unique<ui::DrumDeviceExpanded>(*rig.bridge, registry, rig.id, nullptr);
		win->setBounds(0.0f, 0.0f, ui::DrumDeviceExpanded::kWidth, ui::DrumDeviceExpanded::kMinimumHeight);
		frame();
	}
	void set(dd::Param p, double v) {
		rig.bridge->setField(rig.id, static_cast<size_t>(p), static_cast<float>(v));
		frame();
	}
	void frame() {
		rig.block(2);
		(void)win->updateContent();
	}
	[[nodiscard]] visage::Frame* at(dd::Param p) const { return win->widgetForTest(p); }
};
} // namespace

TEST_CASE("drum window layout: every kind and state fits the editor, nothing clipped, overlapping or cut, at 1x and 1.75x") {
	Window u;
	CHECK(ui::DrumDeviceExpanded::kMinimumHeight + ui::ExpandedOverlay::kTitleHeight + 2.0f * ui::ExpandedOverlay::kPanelPad
	      <= static_cast<float>(Gui::kLogicalHeight));
	const layout_check::Stacked stacked { { u.at(dd::Param::Rotate), &u.win->padForTest() } };
	const auto check = [&] {
		std::string all;
		for (const std::string& fault : layout_check::faults(*u.win, stacked, u.win->headingBoundsForTest())) {
			all += fault + "\n";
		}
		// THE PITCH READOUT is text of its own.
		if (u.win->readoutForTest().isVisible()
		    && ui::textWidth(u.win->readoutForTest().textForTest(), ui::font(ui::kKnobReadoutSize)) > u.win->readoutForTest().width()) {
			all += "readout cut\n";
		}
		CHECK_MESSAGE(all.empty(), all);
	};
	for (const float scale : { 1.0f, 1.75f }) {
		u.win->setDpiScale(scale);
		// Every kind at its defaults' trigger and keys states, then at both ends of every range (the numbers are longest there).
		for (const int end : { 0, -1, 1 }) {
			for (size_t i = 0; end != 0 && i < static_cast<size_t>(dd::Param::kCount); ++i) {
				const device::ParamDesc& d = dd::kParamDescs[i];
				const auto p = static_cast<dd::Param>(i);
				if (d.unit != device::Unit::Choice && p != dd::Param::Enabled && p != dd::Param::Trig) {
					u.set(p, std::clamp(end > 0 ? d.max : d.min, -999.0, 9999.0)); // the unbounded ones: four figures
				}
			}
			for (size_t k = 0; k < feathers::drum::kKindCount; ++k) {
				for (const int trigger : { 0, 1, 2 }) {
					for (const int keys : { 0, 2 }) {
						u.set(dd::Param::Kind, static_cast<double>(k));
						u.set(dd::Param::Trigger, trigger);
						u.set(dd::Param::Keys, keys);
						CAPTURE(scale);
						CAPTURE(end);
						CAPTURE(k);
						CAPTURE(trigger);
						CAPTURE(keys);
						check();
					}
				}
			}
		}
	}
}

TEST_CASE("drum window: a trait pill marks the terrain's own value and shows the bent result, full override at both ends") {
	Window u;
	auto* tone = dynamic_cast<ui::FaderPill*>(u.at(dd::Param::FieldTone));
	REQUIRE(tone != nullptr);
	float first = -1.0f;
	for (const double travel : { 0.0, 2.3 }) {
		u.set(dd::Param::TravelX, travel);
		const float own = dd::rawFieldsOf(u.win->modelForTest().settings()).tone;
		REQUIRE(tone->terrain().has_value());
		CHECK(*tone->terrain() == own);
		// THE LAW, RESTATED: nothing at 0, the terrain at the middle, everything at 1, straight between.
		CHECK(tone->shownAt(0.0) == 0.0f);
		CHECK(tone->shownAt(0.25) == doctest::Approx(own * 0.5f));
		CHECK(tone->shownAt(0.5) == doctest::Approx(own));
		CHECK(tone->shownAt(0.75) == doctest::Approx(own + (1.0f - own) * 0.5f));
		CHECK(tone->shownAt(1.0) == doctest::Approx(1.0f));
		CHECK(own != first); // the mark moved with the drum
		first = own;
	}
	// A PLAIN PILL IS NOT MAPPED.
	CHECK(dynamic_cast<ui::FaderPill&>(*u.at(dd::Param::Decay)).shownAt(0.25) == 0.25f);
}

TEST_CASE("drum window: the cluster's Undo and Redo walk the history, and the master strip's Level stays put with Width hidden") {
	Window u;
	ui::EditHistory history;
	u.win->setModulation(nullptr, &history);
	ui::HistoryButton& undo = u.win->clusterForTest().undoForTest();
	ui::HistoryButton& redo = u.win->clusterForTest().redoForTest();
	CHECK_FALSE(undo.press());
	const auto level = [&] { return u.rig.bridge->fieldAt(u.rig.id, static_cast<size_t>(dd::Param::Level)); };
	const float before = level();
	device::Modulatable& control = u.win->modelForTest().control(dd::Param::Level);
	control.beginGesture();
	control.setValue(-7.0);
	control.endGesture();
	CHECK(level() == -7.0f);
	REQUIRE(undo.press());
	CHECK(level() == before);
	REQUIRE(redo.press());
	CHECK(level() == -7.0f);
	u.set(dd::Param::Kind, static_cast<double>(feathers::drum::Kind::Snare));
	CHECK(u.at(dd::Param::Width)->isVisible());
	const float pan = u.at(dd::Param::Pan)->x();
	const float levelX = u.at(dd::Param::Level)->x();
	CHECK(u.at(dd::Param::Width)->x() < pan);
	CHECK(pan < levelX);
	u.set(dd::Param::Kind, 0.0);
	CHECK_FALSE(u.at(dd::Param::Width)->isVisible());
	CHECK(u.at(dd::Param::Pan)->x() == pan);
	CHECK(u.at(dd::Param::Level)->x() == levelX);
}
