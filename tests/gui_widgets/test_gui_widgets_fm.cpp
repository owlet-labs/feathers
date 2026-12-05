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

// THE FM ENGINE'S STAGE: every parameter of the engine is on it once and nothing else is, the controls fit and do not overlap at the sizes the editor gives the
// stage, the wave pictures are the shapes the knobs mix (by value), and a drag on a knob writes its parameter.

#include "fixtures.h"

#include "plugin/ui/fm_stage.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>

namespace {

using feathers::ParamId;
using feathers::ui::FmStage;

struct FmFixture {
	ParamBridge bridge;
	feathers::BridgeDeviceHost deviceHost { bridge };
	WidgetRegistry registry;
	NotifyTray tray;
	ParamSet params;
	FmStage stage { bridge, registry, &tray };

	explicit FmFixture(float w = 866.0f, float h = 534.0f) {
		stage.setBounds(0.0f, 0.0f, w, h);
		bridge.refresh();
	}
	void set(ParamId id, double value) {
		params.setBase(static_cast<clap_id>(id), value);
		bridge.publish(params);
		bridge.refresh();
	}
};

constexpr double kPi = std::numbers::pi;

} // namespace

TEST_CASE("fm stage: every parameter of the engine is on it once, and nothing else") {
	FmFixture f;
	std::set<uint32_t> want;
	for (size_t i = 0; i < feathers::kFmParamCount; ++i) {
		want.insert(static_cast<uint32_t>(feathers::fmParamId(i)));
	}
	REQUIRE(want.size() == 65);
	std::set<uint32_t> got;
	for (const ParamId id : f.stage.paramsForTest()) {
		CHECK(got.insert(static_cast<uint32_t>(id)).second); // once
	}
	CHECK(got == want);
	// And each is a parameter the table declares, with a tooltip (the honesty and tooltip rules).
	for (const ParamId id : f.stage.paramsForTest()) {
		const ParamDesc* desc = feathers::findParam(static_cast<clap_id>(id));
		REQUIRE(desc != nullptr);
		CHECK(desc->tooltip != nullptr);
		CHECK(desc->key != nullptr);
	}
}

namespace {

/// THE CONTROLS A SLOT SHOWS BY ITS KIND, restated here from what the engine reads: the kind itself always; Basic Shapes the four shapes, coarse, fine, level and start
/// phase; Noise the colour and the level; Sub the octave and the level; Off nothing else.
std::set<uint32_t> shownBy(int slot, int kind) {
	static const std::array<std::array<ParamId, 9>, 4> knobs { {
	    { ParamId::FmASine, ParamId::FmATriangle, ParamId::FmASaw, ParamId::FmASquare, ParamId::FmACoarse, ParamId::FmAFine, ParamId::FmALevel, ParamId::FmAPhase, ParamId::FmAColor },
	    { ParamId::FmBSine, ParamId::FmBTriangle, ParamId::FmBSaw, ParamId::FmBSquare, ParamId::FmBCoarse, ParamId::FmBFine, ParamId::FmBLevel, ParamId::FmBPhase, ParamId::FmBColor },
	    { ParamId::FmCSine, ParamId::FmCTriangle, ParamId::FmCSaw, ParamId::FmCSquare, ParamId::FmCCoarse, ParamId::FmCFine, ParamId::FmNoiseLevel, ParamId::FmCPhase, ParamId::FmNoiseColor },
	    { ParamId::FmDSine, ParamId::FmDTriangle, ParamId::FmDSaw, ParamId::FmDSquare, ParamId::FmDCoarse, ParamId::FmDFine, ParamId::FmSubLevel, ParamId::FmDPhase, ParamId::FmDColor },
	} };
	static const std::array<ParamId, 4> octave { ParamId::FmAOctave, ParamId::FmBOctave, ParamId::FmCOctave, ParamId::FmSubOctave };
	static const std::array<ParamId, 4> kindId { ParamId::FmAKind, ParamId::FmBKind, ParamId::FmCKind, ParamId::FmDKind };
	const auto& k = knobs[static_cast<size_t>(slot)];
	std::set<uint32_t> out { static_cast<uint32_t>(kindId[static_cast<size_t>(slot)]) };
	const auto add = [&](ParamId id) { out.insert(static_cast<uint32_t>(id)); };
	if (kind == 1) {
		for (size_t i = 0; i < 8; ++i) {
			add(k[i]);
		}
	}
	else if (kind == 2) {
		add(k[8]);
		add(k[6]);
	}
	else if (kind == 3) {
		add(octave[static_cast<size_t>(slot)]);
		add(k[6]);
	}
	return out;
}

std::set<uint32_t> routesAndMaster() {
	std::set<uint32_t> out;
	for (const ParamId id : { ParamId::FmFromB, ParamId::FmAmFromB, ParamId::FmRingFromB, ParamId::FmFromNoise, ParamId::FmAFromCAM, ParamId::FmAFromCRing, ParamId::FmFromSub, ParamId::FmAFromDAM, ParamId::FmAFromDRing,
	                          ParamId::FmBFromCFM, ParamId::FmBFromCAM, ParamId::FmBFromCRing, ParamId::FmBFromDFM, ParamId::FmBFromDAM, ParamId::FmBFromDRing, ParamId::FmCFromDFM, ParamId::FmCFromDAM,
	                          ParamId::FmCFromDRing, ParamId::FmMaster, ParamId::FmWidth, ParamId::FmSnapRatios }) {
		out.insert(static_cast<uint32_t>(id));
	}
	return out;
}

} // namespace

TEST_CASE("fm stage: a card shows its slot's kind, the controls that kind has and nothing else; the matrix and master controls always; every parameter shows in some state") {
	std::set<uint32_t> everShown;
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		for (int tabLeft = 0; tabLeft < 2; ++tabLeft) {
			for (int tabRight = 0; tabRight < 2; ++tabRight) {
				f.stage.selectTabForTest(0, tabLeft);
				f.stage.selectTabForTest(1, tabRight);
				const int left = f.stage.shownSlotForTest(0);
				const int right = f.stage.shownSlotForTest(1);
				CHECK(left == (tabLeft == 0 ? 0 : 2));
				CHECK(right == (tabRight == 0 ? 1 : 3));
				for (int kl = 0; kl < 4; ++kl) {
					for (int kr = 0; kr < 4; ++kr) {
						const std::array<ParamId, 4> kindId { ParamId::FmAKind, ParamId::FmBKind, ParamId::FmCKind, ParamId::FmDKind };
						f.set(kindId[static_cast<size_t>(left)], kl);
						f.set(kindId[static_cast<size_t>(right)], kr);
						f.stage.update();
						std::set<uint32_t> want = routesAndMaster();
						for (const uint32_t id : shownBy(left, kl)) {
							want.insert(id);
						}
						for (const uint32_t id : shownBy(right, kr)) {
							want.insert(id);
						}
						std::set<uint32_t> got;
						const std::vector<ParamId> shown = f.stage.visibleParamsForTest();
						for (const ParamId id : shown) {
							CHECK(got.insert(static_cast<uint32_t>(id)).second);
						}
						CAPTURE(tabLeft);
						CAPTURE(tabRight);
						CAPTURE(kl);
						CAPTURE(kr);
						CHECK(got == want);
						everShown.insert(got.begin(), got.end());
					}
				}
			}
		}
	}
	CHECK(everShown.size() == feathers::kFmParamCount);
}

TEST_CASE("fm stage: the controls shown sit inside the stage and clear of one another, at the explore stage's size, the perform stage's and the editor's own narrow slot (375 px, stacked), in every kind") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 1072.0f, 560.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		CHECK(f.stage.compactForTest() == (w < 700.0f));
		for (int tabLeft = 0; tabLeft < 2; ++tabLeft) {
			f.stage.selectTabForTest(0, tabLeft);
			f.stage.selectTabForTest(1, tabLeft);
			for (int kind = 0; kind < 4; ++kind) {
				for (const ParamId id : { ParamId::FmAKind, ParamId::FmBKind, ParamId::FmCKind, ParamId::FmDKind }) {
					f.set(id, kind);
				}
				f.stage.update();
				const auto boxes = f.stage.visibleBoundsForTest();
				REQUIRE(boxes.size() >= 23);
				for (size_t i = 0; i < boxes.size(); ++i) {
					CAPTURE(i);
					CAPTURE(kind);
					CHECK(boxes[i].x() >= 0.0f);
					CHECK(boxes[i].y() >= 0.0f);
					CHECK(boxes[i].right() <= w);
					CHECK(boxes[i].bottom() <= h);
					CHECK(boxes[i].width() > 0.0f);
					CHECK(boxes[i].height() > 0.0f);
					for (size_t j = i + 1; j < boxes.size(); ++j) {
						CAPTURE(j);
						CHECK(!boxes[i].overlaps(boxes[j]));
					}
				}
			}
		}
	}
}

TEST_CASE("fm stage: a routing cell the engine zeroes is greyed: a slot that is Off at either end, and FM into a Noise slot") {
	FmFixture f;
	const std::array<ParamId, 4> kindId { ParamId::FmAKind, ParamId::FmBKind, ParamId::FmCKind, ParamId::FmDKind };
	struct Cellular {
		int to, from;
		std::array<ParamId, 3> id;
	};
	const std::array<Cellular, 6> cells { {
	    { 0, 1, { ParamId::FmFromB, ParamId::FmAmFromB, ParamId::FmRingFromB } },
	    { 0, 2, { ParamId::FmFromNoise, ParamId::FmAFromCAM, ParamId::FmAFromCRing } },
	    { 0, 3, { ParamId::FmFromSub, ParamId::FmAFromDAM, ParamId::FmAFromDRing } },
	    { 1, 2, { ParamId::FmBFromCFM, ParamId::FmBFromCAM, ParamId::FmBFromCRing } },
	    { 1, 3, { ParamId::FmBFromDFM, ParamId::FmBFromDAM, ParamId::FmBFromDRing } },
	    { 2, 3, { ParamId::FmCFromDFM, ParamId::FmCFromDAM, ParamId::FmCFromDRing } },
	} };
	// EVERY COMBINATION OF FOUR KINDS: the cell's state is restated from the engine's rule.
	for (int code = 0; code < 256; ++code) {
		std::array<int, 4> kind {};
		for (int s = 0; s < 4; ++s) {
			kind[static_cast<size_t>(s)] = (code >> (2 * s)) & 3;
			f.set(kindId[static_cast<size_t>(s)], kind[static_cast<size_t>(s)]);
		}
		f.stage.update();
		for (const Cellular& c : cells) {
			for (int which = 0; which < 3; ++which) {
				const bool live = kind[static_cast<size_t>(c.to)] != 0 && kind[static_cast<size_t>(c.from)] != 0 && !(which == 0 && kind[static_cast<size_t>(c.to)] == 2);
				Knob* knob = f.stage.knobForTest(c.id[static_cast<size_t>(which)]);
				REQUIRE(knob != nullptr);
				CAPTURE(code);
				CAPTURE(which);
				CHECK(knob->enabled() == live);
				CHECK(f.stage.routeLiveForTest(c.to, c.from, which) == live);
			}
		}
	}
}

TEST_CASE("fm stage: a tab changes which slot a card shows, by a click, and the other card is untouched") {
	FmFixture f;
	CHECK(f.stage.shownSlotForTest(0) == 0);
	CHECK(f.stage.shownSlotForTest(1) == 1);
	const visage::Bounds b = f.stage.tabsForTest(0).bounds();
	REQUIRE(b.width() > 0.0f);
	auto& tabs = const_cast<feathers::ui::FmTabs&>(f.stage.tabsForTest(0));
	tabs.processMouseDown(at(b.width() * 0.75f, b.height() * 0.5f));
	CHECK(f.stage.shownSlotForTest(0) == 2);
	CHECK(f.stage.shownSlotForTest(1) == 1);
	CHECK(tabs.selected() == 1);
	// C is Noise by default: its colour shows, A's shapes do not.
	const std::vector<ParamId> shown = f.stage.visibleParamsForTest();
	CHECK(std::find(shown.begin(), shown.end(), ParamId::FmNoiseColor) != shown.end());
	CHECK(std::find(shown.begin(), shown.end(), ParamId::FmASine) == shown.end());
	tabs.processMouseDown(at(b.width() * 0.25f, b.height() * 0.5f));
	CHECK(f.stage.shownSlotForTest(0) == 0);
}

TEST_CASE("fm stage: a wave picture draws the series of the shapes its knobs mix") {
	FmFixture f;
	constexpr int kPoints = 400;
	// DEFAULT: a sine, two cycles.
	const std::vector<float> sine = f.stage.pictureForTest(0).samplesForTest(kPoints);
	REQUIRE(sine.size() == static_cast<size_t>(kPoints));
	for (int i = 0; i < kPoints; ++i) {
		CAPTURE(i);
		CHECK(std::abs(sine[static_cast<size_t>(i)] - static_cast<float>(std::sin(2.0 * kPi * 2.0 * i / kPoints))) < 2.0e-3f);
	}
	// B'S PICTURE IS B'S: a triangle alone is the series (8 / pi^2) sum (-1)^((k-1)/2) sin(k x) / k^2 over the odd k.
	f.set(ParamId::FmBSine, 0.0);
	f.set(ParamId::FmBTriangle, 1.0);
	const std::vector<float> tri = f.stage.pictureForTest(1).samplesForTest(kPoints);
	for (int i = 0; i < kPoints; ++i) {
		const double phase = 2.0 * static_cast<double>(i) / kPoints;
		double sum = 0.0;
		for (int k = 1; k <= 201; k += 2) {
			sum += ((k / 2) % 2 == 0 ? 1.0 : -1.0) * std::sin(2.0 * kPi * k * phase) / (static_cast<double>(k) * k);
		}
		CAPTURE(i);
		CHECK(std::abs(tri[static_cast<size_t>(i)] - static_cast<float>(8.0 / (kPi * kPi) * sum)) < 5.0e-3f);
	}
	// AND A's IS UNMOVED BY B's KNOBS.
	const std::vector<float> still = f.stage.pictureForTest(0).samplesForTest(kPoints);
	CHECK(std::equal(sine.begin(), sine.end(), still.begin()));
}

TEST_CASE("fm stage: dragging a knob writes its parameter across the knob's travel") {
	FmFixture f;
	Knob* knob = f.stage.knobForTest(ParamId::FmFromB);
	REQUIRE(knob != nullptr);
	const ParamDesc& desc = descOf(ParamId::FmFromB);
	const visage::Bounds b = knob->bounds();
	const float cx = b.width() * 0.5f;
	const float cy = Knob::kDiameter * 0.5f;
	knob->processMouseDown(at(cx, cy));
	knob->processMouseDrag(at(cx, cy - Knob::kDragRange * 0.5f));
	knob->processMouseUp(at(cx, cy - Knob::kDragRange * 0.5f));
	const std::vector<UiParamEvent> posted = drain(f.bridge);
	REQUIRE(posted.size() == 3);
	CHECK(posted[0].kind == UiParamEvent::Kind::GestureBegin);
	CHECK(posted[1].kind == UiParamEvent::Kind::Value);
	CHECK(posted[2].kind == UiParamEvent::Kind::GestureEnd);
	CHECK(posted[1].id == static_cast<clap_id>(ParamId::FmFromB));
	CHECK(std::abs(posted[1].value - (desc.min + (desc.max - desc.min) * 0.5)) < 1.0e-6);
}

TEST_CASE("fm stage: a capture of the stage on the editor's ground, in several states (FEATHERS_FM_CAPTURE_DIR names where; unset, nothing is written)") {
	const char* dir = std::getenv("FEATHERS_FM_CAPTURE_DIR");
	if (dir == nullptr) {
		return;
	}
	struct Shot {
		const char* name;
		int w, h;
		std::array<int, 2> tab;
		std::array<int, 4> kind; // A..D: 0 Off, 1 Basic, 2 Noise, 3 Sub
	};
	const std::array<Shot, 6> shots { {
	    { "fm_stage", 866, 534, { 0, 0 }, { 1, 1, 2, 3 } },
	    { "fm_stage_cd", 866, 534, { 1, 1 }, { 1, 1, 2, 3 } },
	    { "fm_stage_basic_cd", 866, 534, { 1, 1 }, { 1, 1, 1, 1 } },
	    { "fm_stage_off", 866, 534, { 0, 0 }, { 1, 0, 2, 3 } },
	    { "fm_stage_narrow", 375, 538, { 0, 0 }, { 1, 1, 2, 3 } },
	    { "fm_stage_narrow_cd", 375, 538, { 1, 1 }, { 1, 1, 2, 3 } },
	} };
	for (const Shot& s : shots) {
		visage::ApplicationEditor editor;
		editor.setBounds(0.0f, 0.0f, static_cast<float>(s.w), static_cast<float>(s.h));
		editor.setWindowless(s.w, s.h);
		if (!visage::Renderer::instance().supported()) {
			MESSAGE("SKIP no renderer");
			return;
		}
		editor.onDraw() = [&editor](visage::Canvas& canvas) {
			canvas.setColor(ui::kVoid);
			canvas.fill(0.0f, 0.0f, editor.width(), editor.height());
		};
		ParamBridge bridge;
		feathers::BridgeDeviceHost deviceHost { bridge };
		WidgetRegistry registry;
		NotifyTray tray;
		ParamSet params;
		params.setBase(static_cast<clap_id>(ParamId::FmASaw), 0.6);
		params.setBase(static_cast<clap_id>(ParamId::FmBSine), 0.0);
		params.setBase(static_cast<clap_id>(ParamId::FmBSquare), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::FmFromB), 1.2);
		params.setBase(static_cast<clap_id>(ParamId::FmDSaw), 0.5);
		params.setBase(static_cast<clap_id>(ParamId::FmCTriangle), 0.5);
		const std::array<ParamId, 4> kindId { ParamId::FmAKind, ParamId::FmBKind, ParamId::FmCKind, ParamId::FmDKind };
		for (size_t i = 0; i < 4; ++i) {
			params.setBase(static_cast<clap_id>(kindId[i]), s.kind[i]);
		}
		bridge.publish(params);
		FmStage stage(bridge, registry, &tray);
		editor.addChild(&stage);
		stage.setBounds(0.0f, 0.0f, static_cast<float>(s.w), static_cast<float>(s.h));
		bridge.refresh();
		stage.selectTabForTest(0, s.tab[0]);
		stage.selectTabForTest(1, s.tab[1]);
		for (int i = 0; i < 6; ++i) {
			editor.redrawAll();
			editor.drawWindow();
		}
		const visage::Screenshot& shot = editor.takeScreenshot();
		REQUIRE(shot.width() == s.w);
		shot.save(std::string(dir) + "/" + s.name + ".png");
		editor.removeChild(&stage);
	}
}
