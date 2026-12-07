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
// THE FM ENGINE'S STAGE, over the FM Rack in the root chain: every control of the engine (a lane's FM Source and the rack's own) is on it once and nothing else is, a card shows its slot's kind and the
// controls that kind has, the controls fit and do not overlap at the sizes the editor gives the stage, the wave pictures are the shapes the controls mix (by value), a drag on a knob writes the device's field, and
// the stage follows the record (a lane that loses or gains its source rebuilds it). The root is made by the bridge (`provisionRoot`) and its body is loaded into a running holder, as the plugin's
// provisioning does, so the stage reads what it reads in the editor.

#include "fixtures.h"

#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "plugin/device_registry.h"
#include "plugin/ui/fm_stage.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include "plugin/ui/rack_views.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <set>

namespace {

namespace fr = feathers::fx::fmrack;
namespace fs = feathers::fx::fmsource;
using feathers::ParamId;
using feathers::ui::FmStage;

/// THE HEAD, BUILT AND RUNNING: the bridge makes it, its body (four sources) loads into a holder, and the holder is filed under the head's id as provisioning files it.
struct Head {
	ParamBridge& bridge;
	void* storage = nullptr;
	DeviceInstanceId id = kNoInstance;

	explicit Head(ParamBridge& b) : bridge(b) {
		(void)bridge.provisionRoot(true); // made if the record has none
		id = bridge.rootDevice();
		REQUIRE(id != kNoInstance);
		const device::AudioOps& ops = fr::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		const device::Catalogue catalogue = feathers::hostCatalogue();
		fr::kContainerOps.adopt(storage, catalogue);
		const std::span<const uint8_t> body = bridge.fxBodies().bodyFor(id);
		REQUIRE(fr::kContainerOps.loadState(storage, body.data(), body.size()));
		bridge.fxBodies().attach(id, storage);
	}
	~Head() {
		bridge.fxBodies().detach(id);
		fr::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(fr::kAudioOps.stateAlign));
	}
	Head(const Head&) = delete;
	Head& operator=(const Head&) = delete;

	[[nodiscard]] feathers::rack::RackBridge* lane(size_t i) const { return fr::laneOf(storage, i)->bridge(); }
	/// LANE `i`'S FIRST FM SOURCE.
	[[nodiscard]] DeviceInstanceId source(size_t i) const {
		feathers::rack::RackBridge* b = lane(i);
		for (size_t p = 0; p < b->chainLength(); ++p) {
			const DeviceInstanceId d = b->deviceAtPosition(p);
			if (d != kNoInstance && device::sameTag(b->heldTagOf(d).data(), fs::kTraits.tag)) {
				return d;
			}
		}
		return kNoInstance;
	}
	void setSource(size_t i, fs::Param p, double v) { lane(i)->setField(source(i), static_cast<size_t>(p), static_cast<float>(v)); }
	/// THE KIND THE STAGE SHOWS: 0 off, 1 basic shapes, 2 noise, 3 sub.
	void setKind(size_t i, int kind) {
		setSource(i, fs::Param::Enabled, kind == 0 ? 0.0 : 1.0);
		if (kind > 0) {
			setSource(i, fs::Param::Kind, kind - 1);
		}
	}
	void setRack(fr::Param p, double v) { feathers::BridgeDeviceHost(bridge).setField(id, static_cast<size_t>(p), static_cast<float>(v)); }
	[[nodiscard]] double rack(fr::Param p) const { return feathers::BridgeDeviceHost(bridge).fieldAt(id, static_cast<size_t>(p)); }
};

struct FmFixture {
	ParamBridge bridge;
	Head head { bridge };
	WidgetRegistry registry;
	NotifyTray tray;
	FmStage stage { bridge, registry, &tray };

	explicit FmFixture(float w = 866.0f, float h = 534.0f) {
		stage.setBounds(0.0f, 0.0f, w, h);
		stage.update();
	}
	void kind(int slot, int k) { head.setKind(static_cast<size_t>(slot), k); }
};

constexpr double kPi = std::numbers::pi;
constexpr char kLetter[4] = { 'a', 'b', 'c', 'd' };

std::string key(int slot, fs::Param p) { return std::string(1, kLetter[slot]) + "." + fs::kParamDescs[static_cast<size_t>(p)].key; }
std::string routeKey(size_t pair, size_t kind) { return fr::kParamDescs[static_cast<size_t>(fr::routeParam(pair, kind))].key; }

constexpr std::array<fs::Param, 10> kBasicKnobs { fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::Coarse, fs::Param::Fine, fs::Param::Level, fs::Param::Phase, fs::Param::PitchOct, fs::Param::PitchSemi };

/// THE CONTROLS A SLOT SHOWS BY ITS KIND, restated from what the engine reads: the on switch and the kind always; Basic Shapes the four shapes, coarse, fine, level and start phase; Noise the colour and the level; Sub the
/// octave and the level; Off nothing else.
std::set<std::string> shownBy(int slot, int kind) {
	std::set<std::string> out { key(slot, fs::Param::Enabled), key(slot, fs::Param::Kind) };
	if (kind == 1) {
		for (const fs::Param p : kBasicKnobs) {
			out.insert(key(slot, p));
		}
	}
	else if (kind == 2) {
		out.insert(key(slot, fs::Param::Color));
		out.insert(key(slot, fs::Param::Level));
	}
	else if (kind == 3) {
		out.insert(key(slot, fs::Param::Octave));
		out.insert(key(slot, fs::Param::Level));
	}
	return out;
}

std::set<std::string> routesAndMaster() {
	std::set<std::string> out;
	for (size_t pair = 0; pair < fr::kPairCount; ++pair) {
		for (size_t kind = 0; kind < 3; ++kind) {
			out.insert(routeKey(pair, kind));
		}
	}
	for (const fr::Param p : { fr::Param::Master, fr::Param::Width, fr::Param::Snap }) {
		out.insert(fr::kParamDescs[static_cast<size_t>(p)].key);
	}
	return out;
}

} // namespace

TEST_CASE("fm stage: every control of the engine is on it once, and nothing else") {
	FmFixture f;
	REQUIRE(f.stage.seatedForTest());
	std::set<std::string> want = routesAndMaster();
	for (int s = 0; s < 4; ++s) {
		for (const fs::Param p : { fs::Param::Enabled, fs::Param::Kind, fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::Coarse, fs::Param::Fine, fs::Param::Level, fs::Param::Phase,
		                          fs::Param::Color, fs::Param::Octave, fs::Param::PitchOct, fs::Param::PitchSemi }) {
			want.insert(key(s, p));
		}
	}
	REQUIRE(want.size() == 77);
	std::set<std::string> got;
	for (const std::string& k : f.stage.keysForTest()) {
		CHECK(got.insert(k).second); // once
	}
	CHECK(got == want);
	// THE LABELS READ AS DECLARED (a knob holds a pointer to its label: a label that moved would read as garbage).
	CHECK(std::string(f.stage.knobForTest(routeKey(0, 0))->label()) == "B>A FM");
	CHECK(std::string(f.stage.knobForTest(routeKey(5, 2))->label()) == "D>C Ring");
	CHECK(f.stage.knobForTest(key(3, fs::Param::Coarse)) == nullptr); // Coarse and Fine are value boxes, with Oct and Semi
	CHECK(std::string(f.stage.knobForTest(key(1, fs::Param::Phase))->label()) == "Phase");
	// And each names a control the devices declare, with a tooltip (the honesty and tooltip rules).
	for (const device::ParamDesc& d : fs::kParamDescs) {
		CHECK(d.tooltip != nullptr);
		CHECK(d.key != nullptr);
	}
	for (const device::ParamDesc& d : fr::kParamDescs) {
		CHECK(d.tooltip != nullptr);
	}
}

TEST_CASE("fm stage: before the head is running the stage holds nothing, and it seats itself when the head runs") {
	ParamBridge bridge;
	WidgetRegistry registry;
	NotifyTray tray;
	FmStage stage(bridge, registry, &tray);
	stage.setBounds(0.0f, 0.0f, 866.0f, 534.0f);
	stage.update();
	CHECK(!stage.seatedForTest());
	CHECK(stage.keysForTest().empty());
	CHECK(stage.visibleKeysForTest().empty());
	Head head(bridge); // made and running
	stage.update();
	CHECK(stage.seatedForTest());
	CHECK(stage.keysForTest().size() == 77);
	const size_t builds = stage.rebuildsForTest();
	stage.update(); // nothing moved: nothing is rebuilt
	stage.update();
	CHECK(stage.rebuildsForTest() == builds);
}

TEST_CASE("fm stage: the oscillator in front shows its kind's controls and nothing else of any lane; the routing and master controls always; every control shows in some state") {
	std::set<std::string> everShown;
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		for (int front = 0; front < 4; ++front) {
			f.stage.selectSlotForTest(front);
			CHECK(f.stage.selectedSlotForTest() == front);
			for (int kind = 0; kind < 4; ++kind) {
				f.kind(front, kind);
				f.stage.update();
				std::set<std::string> want = routesAndMaster();
				for (const std::string& k : shownBy(front, kind)) {
					want.insert(k);
				}
				std::set<std::string> got;
				for (const std::string& k : f.stage.visibleKeysForTest()) {
					CHECK(got.insert(k).second);
				}
				CAPTURE(front);
				CAPTURE(kind);
				CHECK(got == want);
				everShown.insert(got.begin(), got.end());
			}
		}
	}
	CHECK(everShown.size() == 77);
}

TEST_CASE("fm stage: the controls shown sit inside the stage and clear of one another, at the explore stage's size, the perform stage's and the editor's own narrow slot (375 px, stacked), in every kind") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 1072.0f, 560.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		CHECK(f.stage.compactForTest() == (w < 700.0f));
		for (int front = 0; front < 4; ++front) {
			f.stage.selectSlotForTest(front);
			for (int kind = 0; kind < 4; ++kind) {
				for (int s = 0; s < 4; ++s) {
					f.kind(s, kind);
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

TEST_CASE("fm stage: the chain view's frame: the chain tabs down the left, the oscillator and its chain inline beside them in one row, the routing below, at every width") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		ModState mod;
		EditHistory history;
		FmFixture f(w, h);
		f.stage.setModulation(&mod, &history);
		f.stage.selectSlotForTest(1);
		const visage::Bounds bar = f.stage.tabBarForTest().bounds();
		const visage::Bounds cell = f.stage.cellBoundsForTest();
		const visage::Bounds chain = f.stage.chainBoundsForTest();
		const visage::Bounds routing = f.stage.routingBoundsForTest();
		// THE BAR IS A COLUMN of the rack's own width, at the left edge, tall as the chain view above the routing, and it holds four tabs.
		CHECK(f.stage.tabBarForTest().isVisible());
		CHECK(bar.width() == doctest::Approx(feathers::ui::RackTabBar::kThickness));
		CHECK(bar.height() > bar.width());
		CHECK(f.stage.tabBarForTest().tabsForTest().size() == 4);
		CHECK(bar.right() <= cell.x());
		CHECK(bar.right() <= chain.x());
		CHECK(bar.bottom() <= routing.y());
		CHECK(cell.bottom() <= routing.y());
		CHECK(chain.bottom() <= routing.y());
		CHECK(cell.width() > 0.0f);
		CHECK(chain.width() > 0.0f);
		CHECK(chain.height() > 0.0f);
		CHECK(chain.right() <= w);
		CHECK(routing.right() <= w);
		// INLINE AT EVERY WIDTH, as a rack's h-flow: the cell, then its chain to the right of it, in ONE row (same top, same height); the narrow slot narrows the cell, it does not stack.
		CHECK(cell.right() <= chain.x());
		CHECK(cell.y() == doctest::Approx(chain.y()));
		CHECK(cell.height() == doctest::Approx(chain.height()));
		CHECK(chain.width() >= 190.0f); // room for a card beside the cell, even at 375 px
		CHECK(chain.height() >= 300.0f); // about a lane's card height (336): the routing block is what the rest goes to
		// NO CONTROL IS HIDDEN BY THE NARROW SLOT: the same keys are on show at 375 px as wide.
		const std::vector<std::string> keys = f.stage.visibleKeysForTest();
		const std::set<std::string> shown(keys.begin(), keys.end());
		std::set<std::string> want = routesAndMaster();
		for (const std::string& k : shownBy(1, f.stage.kindForTest(1))) {
			want.insert(k);
		}
		CHECK(shown == want);
	}
}

TEST_CASE("fm stage: a routing cell the engine zeroes is greyed: a slot that is Off at either end, and FM into a Noise slot") {
	FmFixture f;
	// EVERY COMBINATION OF FOUR KINDS: the cell's state is restated from the engine's rule.
	for (int code = 0; code < 256; ++code) {
		std::array<int, 4> kind {};
		for (int s = 0; s < 4; ++s) {
			kind[static_cast<size_t>(s)] = (code >> (2 * s)) & 3;
			f.kind(s, kind[static_cast<size_t>(s)]);
		}
		f.stage.update();
		for (size_t pair = 0; pair < fr::kPairCount; ++pair) {
			const int to = static_cast<int>(fr::kPairs[pair].to);
			const int from = static_cast<int>(fr::kPairs[pair].from);
			for (int which = 0; which < 3; ++which) {
				const bool live = kind[static_cast<size_t>(to)] != 0 && kind[static_cast<size_t>(from)] != 0 && !(which == 0 && kind[static_cast<size_t>(to)] == 2);
				Knob* knob = f.stage.knobForTest(routeKey(pair, static_cast<size_t>(which)));
				REQUIRE(knob != nullptr);
				CAPTURE(code);
				CAPTURE(which);
				CHECK(knob->enabled() == live);
				CHECK(f.stage.routeLiveForTest(to, from, which) == live);
			}
		}
	}
}

TEST_CASE("fm stage: a press on a chain tab brings that oscillator in front: its controls show, the others' do not") {
	FmFixture f;
	CHECK(f.stage.selectedSlotForTest() == 0);
	feathers::ui::RackTabBar& bar = f.stage.tabBarForTest();
	CHECK(bar.raised(0));
	bar.pressForTest(bar.tabCentre(2));
	CHECK(f.stage.selectedSlotForTest() == 2);
	CHECK(bar.raised(2));
	CHECK(!bar.raised(0));
	// C is Noise by default: its colour shows, A's shapes do not.
	const std::vector<std::string> shown = f.stage.visibleKeysForTest();
	CHECK(std::find(shown.begin(), shown.end(), key(2, fs::Param::Color)) != shown.end());
	CHECK(std::find(shown.begin(), shown.end(), key(0, fs::Param::Sine)) == shown.end());
	bar.pressForTest(bar.tabCentre(0));
	CHECK(f.stage.selectedSlotForTest() == 0);
	const std::vector<std::string> back = f.stage.visibleKeysForTest();
	CHECK(std::find(back.begin(), back.end(), key(0, fs::Param::Sine)) != back.end());
}

TEST_CASE("fm stage: a wave picture draws the series of the shapes its source's controls mix") {
	FmFixture f;
	constexpr int kPoints = 400;
	// DEFAULT: a sine, two cycles.
	const std::vector<float> sine = f.stage.pictureForTest(0)->samplesForTest(kPoints);
	REQUIRE(sine.size() == static_cast<size_t>(kPoints));
	for (int i = 0; i < kPoints; ++i) {
		CAPTURE(i);
		CHECK(std::abs(sine[static_cast<size_t>(i)] - static_cast<float>(std::sin(2.0 * kPi * 2.0 * i / kPoints))) < 2.0e-3f);
	}
	// B'S PICTURE IS B'S: a triangle alone is the series (8 / pi^2) sum (-1)^((k-1)/2) sin(k x) / k^2 over the odd k.
	f.head.setSource(1, fs::Param::Sine, 0.0);
	f.head.setSource(1, fs::Param::Triangle, 1.0);
	const std::vector<float> tri = f.stage.pictureForTest(1)->samplesForTest(kPoints);
	for (int i = 0; i < kPoints; ++i) {
		const double phase = 2.0 * static_cast<double>(i) / kPoints;
		double sum = 0.0;
		for (int k = 1; k <= 201; k += 2) {
			sum += ((k / 2) % 2 == 0 ? 1.0 : -1.0) * std::sin(2.0 * kPi * k * phase) / (static_cast<double>(k) * k);
		}
		CAPTURE(i);
		CHECK(std::abs(tri[static_cast<size_t>(i)] - static_cast<float>(8.0 / (kPi * kPi) * sum)) < 5.0e-3f);
	}
	// AND A's IS UNMOVED BY B's CONTROLS.
	const std::vector<float> still = f.stage.pictureForTest(0)->samplesForTest(kPoints);
	CHECK(std::equal(sine.begin(), sine.end(), still.begin()));
}

TEST_CASE("fm stage: the four pitch boxes: Oct and Semi snap to whole numbers by drag, Coarse and Fine are continuous, every one is a modulation target, and they sit in one row where the cell is wide") {
	FmFixture f;
	f.kind(0, 1);
	f.stage.update();
	const auto field = [&](fs::Param p) { return f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(p)); };
	feathers::ui::ValueBox* boxes[4] = { nullptr, nullptr, nullptr, nullptr };
	const fs::Param params[4] = { fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine };
	const char* names[4] = { "Oct", "Semi", "Coarse", "Fine" };
	for (int i = 0; i < 4; ++i) {
		boxes[i] = dynamic_cast<feathers::ui::ValueBox*>(f.stage.frameForTest(key(0, params[i])));
		REQUIRE(boxes[i] != nullptr);
		CHECK(boxes[i]->isVisible());
		CHECK(boxes[i]->label() == names[i]);
	}
	// ONE ROW at 866 px: the same y and height, left to right in order, none overlapping.
	for (int i = 1; i < 4; ++i) {
		CHECK(boxes[i]->y() == doctest::Approx(boxes[0]->y()));
		CHECK(boxes[i]->height() == doctest::Approx(boxes[0]->height()));
		CHECK(boxes[i]->x() >= boxes[i - 1]->bounds().right());
	}
	// A DRAG UP on each: the whole-number boxes land on whole numbers, the continuous ones need not.
	for (int i = 0; i < 4; ++i) {
		feathers::ui::ValueBox& box = *boxes[i];
		const float x = box.width() * 0.5f;
		box.processMouseDown(at(x, 10.0f));
		box.processMouseDrag(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		box.processMouseUp(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		const double v = field(params[i]);
		CAPTURE(names[i]);
		CHECK(v > 0.0);
		if (i < 2) {
			CHECK(v == doctest::Approx(std::round(v)).epsilon(1.0e-9));
		}
	}
	// EVERY ONE IS A MODULATION TARGET: with a source armed in the lane, each box would take the route.
	f.stage.laneModForTest(0).focus(feathers::ui::macroSourceAt(0));
	f.stage.laneModForTest(0).arm(true);
	for (int i = 0; i < 4; ++i) {
		CAPTURE(names[i]);
		CHECK(boxes[i]->control().display().isDestination);
		CHECK(boxes[i]->mappable(false));
	}
	f.stage.laneModForTest(0).arm(false);
}

TEST_CASE("fm stage: dragging a knob writes the device's field across the knob's travel") {
	FmFixture f;
	Knob* knob = f.stage.knobForTest(routeKey(0, 0));
	REQUIRE(knob != nullptr);
	const device::ParamDesc& desc = fr::kParamDescs[static_cast<size_t>(fr::routeParam(0, 0))];
	const visage::Bounds b = knob->bounds();
	const float cx = b.width() * 0.5f;
	const float cy = Knob::kDiameter * 0.5f;
	knob->processMouseDown(at(cx, cy));
	knob->processMouseDrag(at(cx, cy - Knob::kDragRange * 0.5f));
	knob->processMouseUp(at(cx, cy - Knob::kDragRange * 0.5f));
	CHECK(std::abs(f.head.rack(fr::routeParam(0, 0)) - (desc.min + (desc.max - desc.min) * 0.5)) < 1.0e-6);
	// A LANE'S SOURCE TOO: its level, through the lane's own host.
	Knob* level = f.stage.knobForTest(key(0, fs::Param::Level));
	REQUIRE(level != nullptr);
	const visage::Bounds lb = level->bounds();
	level->processMouseDown(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f));
	level->processMouseDrag(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f + Knob::kDragRange * 0.5f));
	level->processMouseUp(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f + Knob::kDragRange * 0.5f));
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.5).epsilon(1.0e-3));
}

TEST_CASE("fm stage: a lane's cell follows the record: no source says so, and a source put back is edited") {
	FmFixture f;
	const DeviceInstanceId first = f.head.source(0);
	REQUIRE(first != kNoInstance);
	CHECK(f.stage.sourceForTest(0) == first);
	const size_t builds = f.stage.rebuildsForTest();
	// THE LANE LOSES ITS SOURCE: the cell is empty and says so, its controls are gone, the routes it was in are greyed.
	f.head.lane(0)->removeDevice(first);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.stage.rebuildsForTest() == builds + 1);
	CHECK(f.stage.sourceForTest(0) == kNoInstance);
	CHECK(f.stage.kindForTest(0) == 0);
	for (const std::string& k : f.stage.keysForTest()) {
		CHECK(k.rfind("a.", 0) != 0);
	}
	CHECK(f.stage.keysForTest().size() == 77 - 14);
	CHECK(!f.stage.routeLiveForTest(0, 1, 1));
	// A SOURCE ADDED: the cell is back, on the new device, and a write lands on it.
	const DeviceInstanceId second = f.head.lane(0)->addDevice(fs::kTraits.tag);
	REQUIRE(second != kNoInstance);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.stage.rebuildsForTest() == builds + 2);
	CHECK(f.stage.sourceForTest(0) == second);
	CHECK(f.stage.keysForTest().size() == 77);
	f.head.setSource(0, fs::Param::Level, 0.25);
	CHECK(f.head.lane(0)->fieldAt(second, static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.25));
}

TEST_CASE("fm root: the bridge seats it in the root chain with the default body, keeps it while the engine is FM, and switches it off, never removes it, when the engine leaves; the lane is untouched") {
	ParamBridge bridge;
	const size_t before = bridge.chainRecord().length(feathers::kLaneChain);
	CHECK(!bridge.provisionRoot(false)); // nothing to switch off, and nothing is made for another engine
	CHECK(bridge.rootDevice() == kNoInstance);
	CHECK(bridge.provisionRoot(true));
	CHECK(bridge.chainRecord().length(feathers::kLaneChain) == before); // the lane is the user's alone
	REQUIRE(bridge.chainRecord().length(feathers::kRootChain) == 1);
	const DeviceInstanceId head = bridge.rootDevice();
	CHECK(device::sameTag(bridge.chainRecord().rowOf(head).tag.data(), fr::kTraits.tag));
	CHECK(bridge.fxBodies().has(head));
	CHECK(!bridge.provisionRoot(true)); // idempotent
	CHECK(bridge.chainRecord().length(feathers::kRootChain) == 1);
	feathers::BridgeDeviceHost host(bridge);
	const size_t enabled = static_cast<size_t>(fr::Param::Enabled);
	CHECK(host.fieldAt(head, enabled) == 1.0f);
	// THE DEFAULT BODY: four lanes, one source each; A sounds at full level, the others are at level zero, B basic, C noise and D sub.
	{
		Head running(bridge);
		for (size_t lane = 0; lane < 4; ++lane) {
			const DeviceInstanceId source = running.source(lane);
			REQUIRE(source != kNoInstance);
			CHECK(running.lane(lane)->chainLength() == 1);
			CHECK(running.lane(lane)->fieldAt(source, static_cast<size_t>(fs::Param::Level)) == (lane == 0 ? 1.0f : 0.0f));
			CHECK(running.lane(lane)->fieldAt(source, static_cast<size_t>(fs::Param::Kind)) == (lane == 2 ? 1.0f : lane == 3 ? 2.0f : 0.0f));
			CHECK(running.lane(lane)->fieldAt(source, static_cast<size_t>(fs::Param::Enabled)) == 1.0f);
		}
	}
	CHECK(bridge.provisionRoot(false));
	CHECK(host.fieldAt(head, enabled) == 0.0f);
	CHECK(bridge.rootDevice() == head); // switched off, not removed
	CHECK(bridge.provisionRoot(true));
	CHECK(host.fieldAt(head, enabled) == 1.0f);
	CHECK(bridge.rootDevice() == head);
}

TEST_CASE("fm root: it is in the root chain, not the lane: no lane verb reaches it, the lane takes no FM Rack, and the host answers its controls by id") {
	ParamBridge bridge;
	REQUIRE(bridge.provisionRoot(true));
	const DeviceInstanceId head = bridge.rootDevice();
	CHECK(bridge.isRootDevice(head));
	CHECK(bridge.fxSlotOf(head) == feathers::kNoPosition); // a lane position names the user's devices only
	const size_t length = bridge.chainRecord().length(feathers::kLaneChain);
	while (bridge.removeFxDevice(0)) {
	}
	CHECK(bridge.rootDevice() == head);
	CHECK(bridge.addFxDevice(fr::kTraits.tag) == feathers::kNoPosition); // a source sits in the root and nowhere else
	CHECK(bridge.addFxDevice("clip") == 0);
	CHECK(bridge.rootDevice() == head);
	(void)length;
	// THE HOST ANSWERS THE ROOT'S CONTROLS BY ITS ID: a write lands, and the base reads back.
	feathers::BridgeDeviceHost host(bridge);
	const size_t master = static_cast<size_t>(fr::Param::Master);
	host.setField(head, master, 0.25f);
	CHECK(host.fieldAt(head, master) == doctest::Approx(0.25f));
	CHECK(host.fieldsPresentAt(head) == bridge.rootFieldsPresent());
	CHECK(host.fieldsPresentAt(head) > master);
	// AND ITS MODULATED READING, before anything publishes one, is the base (unmodulated is not silent); once the editor's readings publish the row, it is that row's.
	CHECK(host.modulatedFieldAt(head, master) == doctest::Approx(0.25f));
	feathers::DeviceRow published;
	published.fieldsPresent = host.fieldsPresentAt(head);
	published.field[master] = 0.5f;
	bridge.publishModulatedRoot(published);
	CHECK(host.modulatedFieldAt(head, master) == doctest::Approx(0.5f));
}

TEST_CASE("fm stage: the oscillator's chain is where a device is added after a source: the one in front is a row of its cards, and an add lands after the source, in that lane alone") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		// THE EDITOR'S STATE IS DECLARED ABOVE THE STAGE that watches it (the editor's own order: the state outlives its widgets).
		ModState mod;
		EditHistory history;
		FmFixture f(w, h);
		f.stage.setModulation(&mod, &history);
		f.stage.selectSlotForTest(0); // (re-laid with the state given)
		CHECK(mod.childCountForTest() == 0u); // the editor's state stays a lone node: a lane's own state is not parented to it
		ChainColumn* a = f.stage.columnForTest(0);
		REQUIRE(a != nullptr);
		CHECK(a->isVisible());
		CHECK(f.stage.columnForTest(1) == nullptr); // only the one in front is built
		CHECK(a->deviceCount() == 1);
		CHECK(a->hiddenLead() == 1); // the source's card is the cell
		CHECK(a->bounds().width() > 0.0f);
		CHECK(a->bounds().height() > 0.0f);
		// THE COLUMN STANDS IN THE CHAIN'S RECTANGLE.
		CHECK(a->x() >= f.stage.chainBoundsForTest().x());
		CHECK(a->bounds().right() <= f.stage.chainBoundsForTest().right() + 0.5f);
		// AN ADD IN LANE A: after the source, in A alone.
		const DeviceInstanceId source = f.head.source(0);
		const DeviceInstanceId added = a->addDevice("clip");
		REQUIRE(added != kNoInstance);
		feathers::rack::RackBridge* lane = f.head.lane(0);
		lane->drain();
		CHECK(lane->chainLength() == 2);
		CHECK(lane->positionOf(source) == 0);
		CHECK(lane->positionOf(added) == 1);
		CHECK(f.head.lane(1)->chainLength() == 1);
		// THE CARD IS A LANE'S CARD: as tall as the lane grants (kCardUnitHeight, or the room if less), not a fraction of it.
		a->setBounds(a->x(), a->y(), a->width(), a->height()); // (laid out as it stands)
		const float room = std::min(feathers::ui::kCardUnitHeight, f.stage.chainBoundsForTest().height());
		CHECK(a->cardBoundsForTest(added).height() >= room - 24.0f);
		CHECK(a->cardBoundsForTest(added).height() <= feathers::ui::kCardUnitHeight + 0.5f);
		// ANOTHER TAB SHOWS C'S: its column is built and shown, A's is put away.
		f.stage.selectSlotForTest(2);
		CHECK(f.stage.columnForTest(2) != nullptr);
		CHECK(f.stage.columnForTest(2)->isVisible());
		CHECK(!f.stage.columnForTest(0)->isVisible());
		f.stage.selectSlotForTest(0);
		CHECK(f.stage.columnForTest(0)->isVisible());
		CHECK(!f.stage.columnForTest(2)->isVisible());
	}
}

TEST_CASE("fm stage: the four shape handles stand on the plot at their proportions, a press in a quarter takes that quarter's handle to the pointer, and no shape knob is drawn beside the plot") {
	FmFixture f;
	f.stage.update();
	FmWavePicture* picture = const_cast<FmWavePicture*>(f.stage.pictureForTest(0));
	REQUIRE(picture != nullptr);
	REQUIRE(picture->isVisible());
	const float w = picture->width();
	const float h = picture->height();
	REQUIRE(w > 100.0f);
	REQUIRE(h >= 30.0f);
	// NO KNOB LIST: of the cell's controls only coarse, fine, level and phase are knobs; the shapes are the plot's.
	const std::vector<std::string> shown = f.stage.visibleKeysForTest();
	for (const fs::Param p : { fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square }) {
		CHECK(std::find(shown.begin(), shown.end(), key(0, p)) != shown.end()); // a handle
		Knob* knob = f.stage.knobForTest(key(0, p));
		REQUIRE(knob != nullptr);
		CHECK(!knob->isVisible()); // and not a knob
	}
	// WHERE THE HANDLES STAND: the sine at the top of the first quarter (its proportion is 1), the others on the floor, one per quarter.
	const auto field = [&](fs::Param p) { return f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(p)); };
	for (int i = 0; i < 4; ++i) {
		CHECK(feathers::ui::FmWavePicture::handleAt(w * (0.25f * static_cast<float>(i) + 0.1f), w) == i);
		CHECK(std::abs(picture->handlePosition(i).x - w * (0.25f * static_cast<float>(i) + 0.125f)) < 1.0e-3f);
	}
	CHECK(picture->handlePosition(0).y < picture->handlePosition(2).y); // the sine's is higher than the saw's
	// A PRESS IN THE THIRD QUARTER takes the saw's handle to the pointer's height; the others do not move.
	const float x = w * 0.6f;
	const float y = h * 0.5f;
	const double want = feathers::ui::FmWavePicture::valueAt(y, h);
	CHECK(want > 0.3);
	CHECK(want < 0.7);
	picture->processMouseDown(at(x, y));
	CHECK(picture->heldForTest() == 2);
	CHECK(field(fs::Param::Saw) == doctest::Approx(want).epsilon(1.0e-4));
	CHECK(field(fs::Param::Sine) == 1.0f);
	CHECK(field(fs::Param::Triangle) == 0.0f);
	CHECK(field(fs::Param::Square) == 0.0f);
	CHECK(std::abs(picture->handlePosition(2).y - y) < 1.0e-3f);
	// A DRAG MOVES IT, past the top or the floor it is held at 1 or 0, and a drag that begins in one quarter stays on that quarter's handle.
	picture->processMouseDrag(at(w * 0.1f, -40.0f));
	CHECK(field(fs::Param::Saw) == 1.0f);
	CHECK(field(fs::Param::Sine) == 1.0f);
	picture->processMouseDrag(at(w * 0.9f, h + 40.0f));
	CHECK(field(fs::Param::Saw) == 0.0f);
	picture->processMouseUp(at(w * 0.9f, h + 40.0f));
	CHECK(picture->heldForTest() == -1);
	// THE WAVE FOLLOWS: with the saw alone the picture is a saw (its first harmonic is the sine's, a half amplitude).
	f.head.setSource(0, fs::Param::Sine, 0.0);
	f.head.setSource(0, fs::Param::Saw, 1.0);
	const std::vector<float> saw = picture->samplesForTest(400);
	CHECK(saw[50] > 0.2f); // rising through the first quarter of the first cycle
}

TEST_CASE("fm stage: a capture of the stage on the editor's ground, in several states (FEATHERS_FM_CAPTURE_DIR names where; unset, nothing is written)") {
	const char* dir = std::getenv("FEATHERS_FM_CAPTURE_DIR");
	if (dir == nullptr) {
		return;
	}
	struct Shot {
		const char* name;
		int w, h;
		int front;           // the oscillator in front, 0..3
		std::array<int, 4> kind; // A..D: 0 Off, 1 Basic, 2 Noise, 3 Sub
	};
	const std::array<Shot, 5> shots { {
	    { "fm_stage", 866, 534, 0, { 1, 1, 2, 3 } },
	    { "fm_stage_c", 866, 534, 2, { 1, 1, 2, 3 } },
	    { "fm_stage_narrow", 375, 538, 0, { 1, 1, 2, 3 } },
	    { "fm_stage_narrow_d", 375, 538, 3, { 1, 1, 2, 3 } },
	    { "fm_stage_off", 866, 534, 0, { 1, 0, 2, 3 } },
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
		Head head(bridge);
		WidgetRegistry registry;
		NotifyTray tray;
		ModState mod;
		EditHistory history;
		FmStage stage(bridge, registry, &tray);
		stage.setModulation(&mod, &history);
		editor.addChild(&stage);
		stage.setBounds(0.0f, 0.0f, static_cast<float>(s.w), static_cast<float>(s.h));
		head.setSource(0, fs::Param::Saw, 0.6);
		head.setSource(1, fs::Param::Sine, 0.0);
		head.setSource(1, fs::Param::Square, 1.0);
		head.setRack(fr::routeParam(0, 0), 1.2);
		for (size_t i = 0; i < 4; ++i) {
			head.setKind(i, s.kind[i]);
		}
		stage.update();
		stage.selectSlotForTest(s.front);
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