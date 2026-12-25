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

#include "fx/featherverb/featherverb.h"
#include "layout_check.h"
#include "persist_rig.h"
#include "plugin/gui.h"
#include "plugin/ui/featherverb_card.h"
#include "plugin/ui/featherverb_expanded.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/widget_registry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <visage/app.h>

// FEATHERVERB'S WINDOW: its layout in every state, the cloud and its handles, and what is greyed when.

namespace fv = feathers::fx::featherverb;
using namespace feathers;
using P = fv::Param;

namespace {
struct Window {
	persist::Rig rig;
	ui::WidgetRegistry registry;
	ui::ModState mod;
	ui::EditHistory history;
	std::unique_ptr<ui::FeatherverbExpanded> win;
	Window() {
		rig.seat(fv::kTraits.tag);
		rig.block();
		win = std::make_unique<ui::FeatherverbExpanded>(*rig.bridge, registry, rig.id, fv::kDescriptor, nullptr);
		win->setModulation(&mod, &history);
		const visage::Point min = win->minimumSize();
		win->setBounds(0.0f, 0.0f, min.x, min.y);
		frame();
	}
	void set(P p, double v) {
		rig.bridge->setField(rig.id, static_cast<size_t>(p), static_cast<float>(v));
		frame();
	}
	[[nodiscard]] double field(P p) const { return rig.bridge->fieldAt(rig.id, static_cast<size_t>(p)); }
	void frame() {
		rig.block(2);
		(void)win->updateContent();
	}
	[[nodiscard]] visage::Frame* at(P p) const { return win->widgetForTest(p); }
	[[nodiscard]] bool shown(P p) const { return at(p) != nullptr && at(p)->isVisible(); }
};
} // namespace

TEST_CASE("featherverb window layout: every engine and convolution mode fits the editor, nothing clipped, overlapping or cut, at 1x and 1.75x") {
	Window u;
	const visage::Point min = u.win->minimumSize();
	CHECK(min.x <= static_cast<float>(Gui::kLogicalWidth));
	CHECK(min.y + ui::ExpandedOverlay::kTitleHeight + 2.0f * ui::ExpandedOverlay::kPanelPad <= static_cast<float>(Gui::kLogicalHeight));
	for (const float scale : { 1.0f, 1.75f }) {
		u.win->setDpiScale(scale);
		for (int engine = 0; engine < fv::kModes; ++engine) {
			u.set(P::SizeMode, engine);
			for (int conv = 0; conv < fv::kConvModes; ++conv) {
				u.set(P::ConvMode, conv);
				CAPTURE(engine);
				CAPTURE(conv);
				CAPTURE(scale);
				std::string all;
				for (const std::string& fault : layout_check::faults(*u.win, {}, u.win->headingBoundsForTest())) {
					all += fault + "\n";
				}
				CHECK_MESSAGE(all.empty(), all);
				// EVERY CONTROL IS ON THE FACE, bar the ones a mode leaves with nothing to do.
				for (size_t i = 0; i < static_cast<size_t>(P::kCount); ++i) {
					const P p = static_cast<P>(i);
					if (p == P::Enabled || p == P::Hpf || p == P::Lpf) {
						continue;
					}
					CAPTURE(i);
					CHECK(u.shown(p) == !(p == P::Oversample && engine == fv::kAuroraMenu));
				}
			}
		}
	}
}

TEST_CASE("featherverb window: dragging a cloud handle sets the corner its height names, 20 Hz to 20 kHz on a log axis") {
	Window u;
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	const float h = cloud.height();
	struct Drag {
		int handle;
		P param;
		double hz;
	};
	for (const Drag d : { Drag { ui::FeatherverbCloud::HighPass, P::Hpf, 500.0 }, Drag { ui::FeatherverbCloud::LowPass, P::Lpf, 3000.0 } }) {
		const float from = cloud.handleY(d.handle);
		// The axis restated: 7 px of margin, 20 Hz at the bottom, three decades up.
		const float to = static_cast<float>((1.0 - std::log10(d.hz / 20.0) / 3.0) * (h - 14.0f) + 7.0);
		visage::MouseEvent e;
		e.button_id = visage::kMouseButtonLeft;
		e.button_state = visage::kMouseButtonLeft;
		e.position = { 30.0f, from };
		cloud.processMouseDown(e);
		e.position = { 30.0f, to };
		cloud.processMouseDrag(e);
		cloud.processMouseUp(e);
		CHECK(std::exp2(u.field(d.param)) == doctest::Approx(d.hz).epsilon(0.01));
		u.frame();
		CHECK(cloud.handleY(d.handle) == doctest::Approx(to).epsilon(0.01));
	}
}

TEST_CASE("featherverb window: the cloud shows a click's answer while nothing plays, and the live wet while something does") {
	Window u;
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	CHECK(cloud.idleForTest());
	const fv::CloudBand idleLow = cloud.shownForTest()[2];
	CHECK(idleLow.level > 0.0f);
	// A higher high pass, and the click is heard again: the low bands fall.
	u.set(P::Hpf, std::log2(4000.0));
	u.frame();
	CHECK(cloud.shownForTest()[2].level < 0.25f * idleLow.level);
	u.set(P::Hpf, fv::kHpfDefaultLog2);
	u.set(P::Mix, 1.0);
	for (int block = 0; block < 400; ++block) {
		for (size_t i = 0; i < u.rig.l.size(); ++i) {
			u.rig.l[i] = u.rig.r[i] = 0.5f * std::sin(0.13f * static_cast<float>(static_cast<size_t>(block) * u.rig.l.size() + i));
		}
		u.rig.block();
		(void)u.win->updateContent();
	}
	CHECK_FALSE(cloud.idleForTest());
	// THE READINGS FEED THE POINTS, and when the playing stops they die out and the redraws with them.
	CHECK(cloud.dotsForTest().size() > 50);
	std::fill(u.rig.l.begin(), u.rig.l.end(), 0.0f);
	std::fill(u.rig.r.begin(), u.rig.r.end(), 0.0f);
	u.set(P::Mix, 0.0);
	for (int k = 0; k < 4000 && !(cloud.idleForTest() && cloud.dotsForTest().empty()); ++k) {
		std::fill(u.rig.l.begin(), u.rig.l.end(), 0.0f);
		std::fill(u.rig.r.begin(), u.rig.r.end(), 0.0f);
		u.rig.block();
		(void)u.win->updateContent();
	}
	CHECK(cloud.idleForTest());
	CHECK(cloud.dotsForTest().empty());
	(void)cloud.refresh();
	CHECK_FALSE(cloud.refresh());
}

namespace {
/// Every band at `level` (linear), all at one `balance`, with no width.
ui::FeatherverbCloud::Bands bandsAt(float level, float balance) {
	ui::FeatherverbCloud::Bands bands {};
	for (fv::CloudBand& b : bands) {
		b = { level, balance, 0.0f };
	}
	return bands;
}
} // namespace

TEST_CASE("featherverb window: a cloud point stays where it was born, and new ones are born where the band is now") {
	Window u, v;
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	const float middle = cloud.width() * 0.5f;
	for (int k = 0; k < 40; ++k) {
		(void)cloud.tick(bandsAt(0.05f, -0.5f));
		(void)v.win->cloudForTest().tick(bandsAt(0.05f, -0.5f));
	}
	const auto before = cloud.dotsForTest();
	REQUIRE(before.size() > 100);
	uint32_t newest = 0;
	for (const auto& d : before) {
		CHECK(d.x < middle);
		newest = std::max(newest, d.serial);
	}
	// NO CLOCK AND NO CHANCE: the same ticks give the same points.
	const auto twin = v.win->cloudForTest().dotsForTest();
	REQUIRE(twin.size() == before.size());
	CHECK(twin.back().x == before.back().x);
	CHECK(twin.back().y == before.back().y);
	// THE BAND GOES RIGHT.
	for (int k = 0; k < 10; ++k) {
		(void)cloud.tick(bandsAt(0.05f, 0.5f));
	}
	size_t survivors = 0, born = 0;
	for (const auto& d : cloud.dotsForTest()) {
		if (d.serial <= newest) {
			const auto was = std::find_if(before.begin(), before.end(), [&](const auto& o) { return o.serial == d.serial; });
			REQUIRE(was != before.end());
			CHECK(d.x == was->x);
			CHECK(d.y == was->y);
			++survivors;
		}
		else {
			CHECK(d.x > middle);
			++born;
		}
	}
	CHECK(survivors > 50);
	CHECK(born > 20);
}

TEST_CASE("featherverb window: cloud points fade in and out, die out in silence, and louder bands bear more and brighter") {
	Window u;
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	const auto run = [&](float level, int ticks) {
		bool alive = false;
		for (int k = 0; k < ticks; ++k) {
			alive = cloud.tick(bandsAt(level, 0.0f));
		}
		return alive;
	};
	const auto meanHeat = [&] {
		float sum = 0.0f;
		for (const auto& d : cloud.dotsForTest()) {
			sum += d.heat;
		}
		return sum / static_cast<float>(cloud.dotsForTest().size());
	};
	(void)run(0.003f, 120);
	const size_t quiet = cloud.dotsForTest().size();
	const float dim = meanHeat();
	(void)run(0.0f, 100);
	(void)run(0.08f, 120);
	CHECK(cloud.dotsForTest().size() > 2 * quiet);
	CHECK(meanHeat() > 2.0f * dim);
	// ONE POINT'S LIFE: faint at birth, full in the middle, faint at the end.
	(void)run(0.0f, 100);
	(void)run(0.08f, 2);
	REQUIRE_FALSE(cloud.dotsForTest().empty());
	const uint32_t first = cloud.dotsForTest().front().serial;
	std::vector<float> alphas;
	for (int k = 0; k < ui::FeatherverbCloud::kLongestLife + 2; ++k) {
		for (const auto& d : cloud.dotsForTest()) {
			if (d.serial == first) {
				alphas.push_back(d.alpha);
			}
		}
		(void)cloud.tick(bandsAt(0.0f, 0.0f));
	}
	REQUIRE(alphas.size() + 2 >= static_cast<size_t>(ui::FeatherverbCloud::kShortestLife) - 2);
	CHECK(alphas.front() < 0.3f);
	CHECK(*std::max_element(alphas.begin(), alphas.end()) == 1.0f);
	CHECK(alphas.back() < 0.1f);
	// SILENCE: none left, and then nothing to redraw.
	CHECK(cloud.dotsForTest().empty());
	CHECK_FALSE(run(0.0f, 1));
}

TEST_CASE("featherverb window: a band's points spread in height as a bell, into both neighbours' strips") {
	Window u;
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	constexpr size_t kBand = 10;
	ui::FeatherverbCloud::Bands bands {};
	bands[kBand] = { 0.1f, 0.0f, 0.0f };
	const float own = cloud.yOfHz(fv::cloudBandHz(kBand));
	const float spacing = cloud.yOfHz(fv::cloudBandHz(kBand - 1)) - own; // the band below is lower on the face
	REQUIRE(spacing > 5.0f);
	std::vector<float> off; // in spacings
	uint32_t seen = 0;
	for (int k = 0; k < 2000; ++k) {
		(void)cloud.tick(bands);
		for (const auto& d : cloud.dotsForTest()) {
			if (d.serial >= seen) {
				off.push_back((d.y - own) / spacing);
				seen = d.serial + 1;
			}
		}
	}
	REQUIRE(off.size() > 500);
	float sum = 0.0f;
	size_t within = 0, above = 0, below = 0;
	for (const float f : off) {
		sum += f;
		CHECK(std::fabs(f) <= 1.6f + 1.0e-4f); // two sigma
		within += std::fabs(f) <= 0.8f ? 1 : 0;
		above += f < -0.5f ? 1 : 0; // past the half way to a neighbour: in its strip
		below += f > 0.5f ? 1 : 0;
	}
	const float n = static_cast<float>(off.size());
	CHECK(std::fabs(sum / n) < 0.08f);
	CHECK(above > off.size() / 8);
	CHECK(below > off.size() / 8);
	// A BELL, not a flat strip: of those inside two sigma, 72% lie inside one (flat would put half there).
	CHECK(static_cast<float>(within) / n == doctest::Approx(0.715f).epsilon(0.08));
}

TEST_CASE("featherverb window: under reduced motion the cloud bears no points") {
#ifdef _WIN32
	(void)_putenv_s("FEATHERS_REDUCED_MOTION", "1");
#else
	(void)setenv("FEATHERS_REDUCED_MOTION", "1", 1);
#endif
	Window u;
#ifdef _WIN32
	(void)_putenv_s("FEATHERS_REDUCED_MOTION", "");
#else
	(void)unsetenv("FEATHERS_REDUCED_MOTION");
#endif
	ui::FeatherverbCloud& cloud = u.win->cloudForTest();
	for (int k = 0; k < 40; ++k) {
		CHECK_FALSE(cloud.tick(bandsAt(0.05f, 0.0f)));
	}
	CHECK(cloud.dotsForTest().empty());
}

TEST_CASE("featherverb window: Sub Thru is greyed unless HP Wet filters a dry Mix turned down; Blend, Pre, Feedback and Stretch by the Conv mode") {
	Window u;
	const auto subThru = [&] { return dynamic_cast<ui::SwitchChip*>(u.at(P::SubThru))->enabled(); };
	CHECK_FALSE(subThru());
	u.set(P::HpWet, std::log2(300.0));
	CHECK(subThru());
	u.set(P::Dub, 1.0);
	CHECK_FALSE(subThru());
	u.set(P::Dub, 0.0);
	u.set(P::Mix, 0.0);
	CHECK_FALSE(subThru());
	// DUB sits in the output strip immediately left of Mix, with nothing between.
	REQUIRE(u.at(P::Dub)->parent() == &u.win->masterForTest());
	REQUIRE(u.at(P::Mix)->parent() == &u.win->masterForTest());
	CHECK(u.at(P::Dub)->right() + ui::MasterStrip::kGap == doctest::Approx(u.at(P::Mix)->x()));
	// BALANCE is on the face and reads "off" at its bottom, three seconds by default.
	REQUIRE(u.shown(P::Balance));
	CHECK(dynamic_cast<ui::Knob*>(u.at(P::Balance))->printedText() == "3s");
	u.set(P::Balance, fv::kBalanceOffLog2);
	CHECK(dynamic_cast<ui::Knob*>(u.at(P::Balance))->printedText() == "off");

	const auto knob = [&](P p) { return dynamic_cast<ui::Knob*>(u.at(p))->enabled(); };
	for (const int conv : { fv::kConvOff, fv::kConvParallel, fv::kConvOnly }) {
		u.set(P::ConvMode, conv);
		CAPTURE(conv);
		CHECK(knob(P::ConvBlend) == (conv == fv::kConvParallel));
		CHECK(knob(P::ConvPredelay) == (conv != fv::kConvOff));
		CHECK(knob(P::ConvFeedback) == (conv != fv::kConvOff));
		CHECK(u.win->stretchKnobForTest().enabled() == (conv != fv::kConvOff));
	}
}

namespace {
void save(visage::Frame& frame, float w, float h, const std::string& path) {
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, w, h);
	editor.addChild(&frame);
	editor.setWindowless(static_cast<int>(w), static_cast<int>(h));
	if (visage::Renderer::instance().supported()) {
		editor.redrawAll();
		editor.drawWindow();
		editor.drawWindow();
		editor.takeScreenshot().save(path.c_str());
	}
	editor.removeChild(&frame);
}

/// Plucks of noise through a falling low pass, a different one each side.
void play(Window& u, int blocks, ui::FeatherverbCard* card) {
	uint32_t seed = 0x1234u;
	float low[2] {};
	for (int block = 0; block < blocks; ++block) {
		const float env = std::exp(-static_cast<float>(block % 180) / 40.0f);
		for (size_t i = 0; i < u.rig.l.size(); ++i) {
			float* side[2] = { &u.rig.l[i], &u.rig.r[i] };
			for (int c = 0; c < 2; ++c) {
				seed = seed * 1664525u + 1013904223u;
				const float n = static_cast<float>(seed >> 16) / 32768.0f - 1.0f;
				low[c] += (0.05f + 0.6f * env) * (n - low[c]);
				*side[c] = 0.5f * env * low[c];
			}
		}
		u.rig.block();
		(void)u.win->updateContent();
		if (card != nullptr) {
			(void)card->updateContent();
		}
	}
}
} // namespace

TEST_CASE("PHOTO: featherverb's window idle and playing, and its card (writes only under FEATHERS_FVERB_SHOT, a directory)") {
	const char* dir = std::getenv("FEATHERS_FVERB_SHOT");
	if (dir == nullptr) {
		return;
	}
	Window u;
	const visage::Point min = u.win->minimumSize();
	save(*u.win, min.x, min.y, std::string(dir) + "/window-idle.png");
	u.set(P::Mix, 0.6);
	u.set(P::ConvMode, fv::kConvParallel);
	u.set(P::HpWet, std::log2(200.0));
	ui::FeatherverbCard card(*u.rig.bridge, u.rig.id, nullptr);
	card.setBounds(0.0f, 0.0f, 216.0f, 336.0f);
	play(u, 600, &card);
	save(*u.win, min.x, min.y, std::string(dir) + "/window-playing.png");
	play(u, 4, &card); // a few ticks on: the same points, a few spent and a few born
	save(*u.win, min.x, min.y, std::string(dir) + "/window-playing-later.png");
	save(card, 216.0f, 336.0f, std::string(dir) + "/card.png");
}
