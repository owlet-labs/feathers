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

#include "layout_check.h"
#include "mod/arp/pattern_device.h"
#include "persist_rig.h"
#include "plugin/gui.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/pattern_expanded.h"
#include "plugin/ui/widget_registry.h"

// THE PATTERN WINDOW: its layout in every state, the trait pills, the two drawers and the groove unit.

namespace pt = feathers::mod::arp::pat;
namespace gn = feathers::mod::arp::genes;
using namespace feathers;
using Field = pt::Field;
using Global = pt::Global;

namespace {
struct Window {
	persist::Rig rig;
	ui::WidgetRegistry registry;
	ui::ModState mod;
	ui::EditHistory history;
	std::unique_ptr<ui::PatternExpanded> win;
	Window() {
		rig.seat(pt::kTraits.tag);
		rig.block();
		win = std::make_unique<ui::PatternExpanded>(*rig.bridge, registry, rig.id, nullptr);
		win->setModulation(&mod, &history);
		const visage::Point min = win->minimumSize();
		win->setBounds(0.0f, 0.0f, min.x, min.y);
		frame();
	}
	void set(size_t index, double v) {
		rig.bridge->setField(rig.id, index, static_cast<float>(v));
		frame();
	}
	void frame() {
		rig.block(2);
		(void)win->updateContent();
	}
	[[nodiscard]] visage::Frame* at(size_t index) const { return win->widgetForTest(index); }
};
} // namespace

TEST_CASE("pattern window layout: every mode, Cycle, both drawers and a selected step fit the editor, nothing clipped, overlapping or cut, at 1x and 1.75x") {
	Window u;
	const visage::Point min = u.win->minimumSize();
	CHECK(min.x <= 820.0f);
	CHECK(min.y + ui::ExpandedOverlay::kTitleHeight + 2.0f * ui::ExpandedOverlay::kPanelPad <= static_cast<float>(Gui::kLogicalHeight));
	const auto check = [&] {
		layout_check::Stacked stacked { { &u.win->rotateForTest(), &u.win->terrain() } }; // Rotate lies on the pad by design
		// And the tabs' chips, boxes and grips lie on the tab strip.
		const visage::Frame& tabs = u.win->tabsForTest();
		for (const visage::Frame* child : u.win->children()) {
			if (child != &tabs && child->y() >= tabs.y() && child->bottom() <= tabs.bottom()) {
				stacked.push_back({ child, &tabs });
			}
		}
		std::string all;
		for (const std::string& fault : layout_check::faults(*u.win, stacked, u.win->headingBoundsForTest())) {
			all += fault + "\n";
		}
		// The step inspector is one element to the walk above: its own parts are checked inside it.
		for (const std::string& fault : layout_check::faults(u.win->inspector())) {
			all += "inspector: " + fault + "\n";
		}
		CHECK_MESSAGE(all.empty(), all);
	};
	for (const float scale : { 1.0f, 1.75f }) {
		u.win->setDpiScale(scale);
		for (const bool cycling : { false, true }) {
			u.set(pt::at(Global::PlayMode), cycling ? 1.0 : 0.0);
			for (int m = 0; m < static_cast<int>(gn::Mode::kCount); ++m) {
				u.set(pt::at(0, Field::Mode), m);
				u.set(pt::at(Global::HumanizeMode), 3.0); // Swing 16: the feel's amount shows
				u.set(pt::at(Global::Run), 1.0);
				CAPTURE(scale);
				CAPTURE(cycling);
				CAPTURE(m);
				u.win->setMoreOpen(false);
				u.win->setOutputsOpen(false);
				check();
				u.win->lane().select(3, 0);
				u.frame();
				check();
				u.win->lane().select(-1, 0);
				u.win->setMoreOpen(true);
				check();
				u.win->setOutputsOpen(true);
				check();
				u.win->setOutputsOpen(false);
			}
		}
	}
}

TEST_CASE("pattern window: a trait pill marks the terrain's own value for the focused pattern, and the groups close up over a pin the mode does not read") {
	Window u;
	const auto leap = [&](size_t pattern) {
		// THE ROW THE PIN SCALES, read at the pattern's place: restated from the device's place, not through the window.
		std::vector<float> row(pt::kParamCount);
		for (size_t i = 0; i < row.size(); ++i) {
			row[i] = u.rig.bridge->fieldAt(u.rig.id, i);
		}
		const pt::Settings s = pt::settingsOf(row.data(), row.size());
		const gn::Place place = pt::PatternDevice::placeOf(s.patterns[pattern], u.win->terrain().handNow().residue);
		const gn::Row r = gn::pinRow(gn::Pin::Leap);
		return gn::readRow(r, place.phase[static_cast<size_t>(r)]);
	};
	const auto pill = [&](gn::Pin p) -> ui::FaderPill& { return *u.win->pills()[static_cast<size_t>(p)]; };
	float first = -1.0f;
	for (const double x : { 0.0, 0.37 }) {
		u.set(pt::at(0, Field::PlaceX), x);
		const float own = leap(0);
		REQUIRE(pill(gn::Pin::Leap).terrain().has_value());
		CHECK(*pill(gn::Pin::Leap).terrain() == own);
		// UNTOUCHED READS AS THE TERRAIN; the ends override it.
		CHECK(pill(gn::Pin::Leap).shownAt(0.5) == doctest::Approx(own));
		CHECK(pill(gn::Pin::Leap).shownAt(0.0) == 0.0f);
		CHECK(pill(gn::Pin::Leap).shownAt(1.0) == doctest::Approx(1.0f));
		CHECK(own != first);
		first = own;
	}
	// PATTERN 2'S PILLS READ PATTERN 2'S PLACE.
	u.set(pt::at(1, Field::PlaceX), 0.81);
	u.win->setFocus(1);
	u.frame();
	CHECK(*pill(gn::Pin::Leap).terrain() == leap(1));
	CHECK(leap(1) != leap(0));
	// GROUPS CLOSE UP: Melody hides Glide and Detail, so the Phrase column's next pill moves up into their place.
	u.win->setFocus(0);
	u.set(pt::at(0, Field::Mode), static_cast<double>(gn::Mode::TbGlide));
	// (TB reads Repeat, Accent, Glide; Chords reads Repeat, Answer, Accent.)
	CHECK_FALSE(pill(gn::Pin::Answer).isVisible());
	const auto follows = [&](gn::Pin below, gn::Pin above) { return pill(below).y() - pill(above).bottom() == 4.0f; };
	CHECK(follows(gn::Pin::Accent, gn::Pin::Repeat));
	CHECK(follows(gn::Pin::Glide, gn::Pin::Accent));
	// EVERY TRAIT'S NAME HAS ITS OWN BAND, so the terrain's mark cannot run through it.
	for (const auto& p : u.win->pills()) {
		if (p->isVisible()) {
			CHECK(p->captionBand() >= 14.0f);
			CHECK(p->height() - p->captionBand() >= 10.0f);
		}
	}
	u.set(pt::at(0, Field::Mode), static_cast<double>(gn::Mode::Chords));
	CHECK_FALSE(pill(gn::Pin::Glide).isVisible());
	CHECK(follows(gn::Pin::Answer, gn::Pin::Repeat));
	CHECK(follows(gn::Pin::Accent, gn::Pin::Answer));
}

TEST_CASE("pattern window: More and Outputs start folded and open over the lane, one at a time, and the Outputs button marks a routed source and an armed one") {
	Window u;
	const auto shown = [&](size_t i) { return u.at(i)->isVisible(); };
	const size_t seed = pt::at(Global::Seed);
	const ui::SourceArm* arm = u.win->armForTest(0);
	REQUIRE(arm != nullptr);
	CHECK_FALSE(shown(seed));
	CHECK_FALSE(arm->isVisible());
	CHECK(u.win->lane().isVisible());
	// WHAT THE CARD HAS STAYS OUT OF THE FOLDS.
	for (const Global g : { Global::Keys, Global::Latch, Global::PlayMode, Global::Wobble, Global::WobbleAmount }) {
		CHECK(shown(pt::at(g)));
	}
	u.win->setMoreOpen(true);
	CHECK(shown(seed));
	CHECK(shown(pt::at(Global::Offset)));
	CHECK(shown(pt::at(Global::Run)));
	CHECK_FALSE(u.win->lane().isVisible());
	CHECK_FALSE(arm->isVisible());
	u.win->setOutputsOpen(true);
	CHECK_FALSE(shown(pt::at(Global::Offset)));
	CHECK(arm->isVisible());
	CHECK_FALSE(u.win->moreForTest().openForTest());
	u.win->setOutputsOpen(false);
	CHECK(u.win->lane().isVisible());
	// THE MARK: nothing, then routed, then armed over it.
	using Mark = ui::FoldButton::Mark;
	u.frame();
	CHECK(u.win->outputsForTest().markForTest() == Mark::None);
	const backplane::Source source = backplane::Source::output(u.rig.id, 1);
	const DeviceInstanceId after = u.rig.bridge->addDevice(pt::kTraits.tag); // a device after it: a route's destination
	REQUIRE(after != kNoInstance);
	const backplane::Destination dst = backplane::Destination::control(after, pt::at(Global::Nudge));
	u.rig.bridge->setRouteAmount(source, dst, 0.3f);
	u.frame();
	REQUIRE(u.rig.bridge->routeAmount(source, dst) == 0.3f);
	CHECK(u.win->outputsForTest().markForTest() == Mark::Routed);
	u.mod.focus(source);
	u.mod.arm(true);
	u.frame();
	CHECK(u.win->outputsForTest().markForTest() == Mark::Armed);
	u.mod.arm(false);
	u.rig.bridge->setRouteAmount(source, dst, 0.0f);
	u.frame();
	CHECK(u.win->outputsForTest().markForTest() == Mark::None);
}

TEST_CASE("pattern window: the groove unit's amount is grey while Wobble is 0 and live once it moves") {
	Window u;
	CHECK_FALSE(u.win->wobbleAmountForTest().active());
	u.set(pt::at(Global::Wobble), 3.5);
	CHECK(u.win->wobbleAmountForTest().active());
	u.set(pt::at(Global::Wobble), 0.0);
	CHECK_FALSE(u.win->wobbleAmountForTest().active());
}
