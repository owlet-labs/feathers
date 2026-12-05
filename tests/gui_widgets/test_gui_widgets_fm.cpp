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
	// THE STAGE SHOWS THE ORIGINAL 27 until the slot cards come (the slots' other controls are declared but not yet on screen).
	for (size_t i = 0; i < feathers::kFmLegacyParamCount; ++i) {
		want.insert(static_cast<uint32_t>(feathers::fmParamId(i)));
	}
	REQUIRE(want.size() == 27);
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

TEST_CASE("fm stage: the controls sit inside the stage and clear of one another, at the explore stage's size, the perform stage's and the editor's own narrow slot (375 px, stacked)") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 1072.0f, 560.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		const auto boxes = f.stage.controlBoundsForTest();
		REQUIRE(boxes.size() == 27);
		for (size_t i = 0; i < boxes.size(); ++i) {
			CAPTURE(i);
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

TEST_CASE("fm stage: a capture of the stage on the editor's ground (FEATHERS_FM_CAPTURE_DIR names where; unset, nothing is written)") {
	const char* dir = std::getenv("FEATHERS_FM_CAPTURE_DIR");
	if (dir == nullptr) {
		return;
	}
	constexpr int w = 866;
	constexpr int h = 534;
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
	editor.setWindowless(w, h);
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
	bridge.publish(params);
	FmStage stage(bridge, registry, &tray);
	editor.addChild(&stage);
	stage.setBounds(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
	bridge.refresh();
	for (int i = 0; i < 6; ++i) {
		editor.redrawAll();
		editor.drawWindow();
	}
	const visage::Screenshot& shot = editor.takeScreenshot();
	REQUIRE(shot.width() == w);
	shot.save(std::string(dir) + "/fm_stage.png");
	editor.removeChild(&stage);
}
