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
#include "layout_check.h"
#include "menu_placement_check.h"

#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "plugin/device_registry.h"
#include "plugin/ui/chain_column.h"
#include "plugin/ui/fm_source_card.h"
#include "plugin/ui/sampler_card.h"
#include "plugin/ui/fm_stage.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"

#include "plugin/ui/rack_views.h"

#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <optional>
#include <set>

namespace {

namespace fr = feathers::fx::fmrack;
namespace fs = feathers::fx::fmsource;
using feathers::ParamId;
using feathers::ui::FmStage;

/// THE HEAD, BUILT AND RUNNING: the bridge makes it, its body (one oscillator, in A) loads into a holder, and the holder is filed under the head's id as provisioning files it.
struct Head {
	ParamBridge& bridge;
	void* storage = nullptr;
	DeviceInstanceId id = kNoInstance;

	/// `four`: C's oscillator made noise and D's a sub, as the cases about the four kinds together want them; off, the lanes are the default patch's.
	explicit Head(ParamBridge& b, bool four = true) : bridge(b) {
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
		for (size_t i = 1; four && i < fr::kLaneCount; ++i) {
			setSource(i, fs::Param::Level, 0.0);
			setSource(i, fs::Param::Kind, i == 2 ? 1.0 : i == 3 ? 2.0 : 0.0);
			lane(i)->drain();
		}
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
	// THE EDITOR'S STATE IS DECLARED ABOVE THE STAGE that watches it (the editor's own order: the state outlives its widgets).
	ModState mod;
	EditHistory history;
	FmStage stage { bridge, registry, &tray };

	explicit FmFixture(float w = 866.0f, float h = 534.0f) {
		stage.setModulation(&mod, &history);
		stage.setBounds(0.0f, 0.0f, w, h);
		stage.update();
	}
	void kind(int slot, int k) { head.setKind(static_cast<size_t>(slot), k); }
	/// OSCILLATOR `slot`'S CARD, in its chain (the oscillator is brought in front first), re-laid for its kind as it stands.
	feathers::ui::FmSourceCard* card(int slot) {
		stage.selectSlotForTest(slot);
		stage.update();
		feathers::ui::ChainColumn* column = stage.columnForTest(slot);
		REQUIRE(column != nullptr);
		auto* c = dynamic_cast<feathers::ui::FmSourceCard*>(column->cardOf(head.source(static_cast<size_t>(slot))));
		REQUIRE(c != nullptr);
		(void)c->updateContent();
		return c;
	}
};

constexpr double kPi = std::numbers::pi;

/// THE OSCILLATOR'S CONTROLS THE CARD SHOWS BY THE SOURCE'S KIND (0 Basic Shapes, 1 Noise, 2 Sub, 4 Sample), restated from what the engine reads: the kind always; Basic Shapes the four shapes (the picture), Oct, Semi, Coarse, Fine, Level and
/// Phase; Noise the colour and the level; Sub the octave and the level. The on switch is the card head's.
std::set<fs::Param> cardShows(int kind) {
	std::set<fs::Param> out { fs::Param::Kind };
	if (kind == 0) {
		for (const fs::Param p : { fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine, fs::Param::Level, fs::Param::Phase, fs::Param::RatioNum, fs::Param::RatioDen, fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread }) {
			out.insert(p);
		}
	}
	else if (kind == 1) {
		out.insert(fs::Param::Color);
		out.insert(fs::Param::Level);
	}
	else if (kind == static_cast<int>(fs::Kind::Sample)) {
		// A SAMPLE: its file's controls, a Basic slot's pitch and its stack; no start phase, no shapes.
		for (const fs::Param p : { fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread, fs::Param::Level, fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine, fs::Param::RatioNum, fs::Param::RatioDen, fs::Param::SampleRoot, fs::Param::SampleStart, fs::Param::SampleEnd, fs::Param::SampleLoop,
		                         fs::Param::SamplePlay, fs::Param::SampleLoopStart, fs::Param::SampleLoopEnd, fs::Param::SampleCrossfade, fs::Param::SampleFadeIn, fs::Param::SampleFadeOut,
		                         fs::Param::SampleSpeed, fs::Param::SampleReverse, fs::Param::SampleKeyFollow, fs::Param::SamplePlayStyle, fs::Param::SampleOffset }) {
			out.insert(p);
		}
	}
	else {
		out.insert(fs::Param::Octave);
		out.insert(fs::Param::Level);
	}
	for (const fs::Param p : { fs::Param::Warp1Type, fs::Param::Warp1Amount, fs::Param::Warp1In, fs::Param::Warp2Type, fs::Param::Warp2Amount, fs::Param::Warp2In }) {
		out.insert(p); // in an FM lane, in every kind
	}
	return out;
}

constexpr std::array<fs::Param, 39> kCardParams { fs::Param::Warp1Type, fs::Param::Warp1Amount, fs::Param::Warp1In, fs::Param::Warp2Type, fs::Param::Warp2Amount, fs::Param::Warp2In, fs::Param::Kind, fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine,
	                                               fs::Param::Level, fs::Param::Phase, fs::Param::Color, fs::Param::Octave, fs::Param::RatioNum, fs::Param::RatioDen, fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread,
	                                               fs::Param::SampleRoot, fs::Param::SampleStart, fs::Param::SampleEnd, fs::Param::SampleLoop, fs::Param::SamplePlay, fs::Param::SampleLoopStart,
	                                               fs::Param::SampleLoopEnd, fs::Param::SampleCrossfade, fs::Param::SampleFadeIn, fs::Param::SampleFadeOut, fs::Param::SampleSpeed, fs::Param::SampleReverse,
	                                               fs::Param::SampleKeyFollow, fs::Param::SamplePlayStyle, fs::Param::SampleOffset };
/// THE KINDS THE CARD CASES WALK (the Wavetable has its own cases): Basic Shapes, Noise, Sub and Sample.
constexpr std::array<int, 4> kCardKinds { 0, 1, 2, static_cast<int>(fs::Kind::Sample) };

std::set<std::string> mixKeys() {
	std::set<std::string> out;
	for (const fr::Param p : { fr::Param::Master, fr::Param::Width, fr::Param::Snap }) {
		out.insert(fr::kParamDescs[static_cast<size_t>(p)].key);
	}
	return out;
}

} // namespace

TEST_CASE("fm stage: the stage holds the three mix controls once each, and the oscillators' controls, their warps included, are their cards'") {
	FmFixture f;
	REQUIRE(f.stage.seatedForTest());
	const std::set<std::string> want = mixKeys();
	REQUIRE(want.size() == 3);
	std::set<std::string> got;
	for (const std::string& k : f.stage.keysForTest()) {
		CHECK(got.insert(k).second); // once
	}
	CHECK(got == want);
	// THE LABELS READ AS DECLARED (a knob holds a pointer to its label: a label that moved would read as garbage).
	CHECK(std::string(f.stage.knobForTest(fr::kParamDescs[static_cast<size_t>(fr::Param::Master)].key)->label()) == "Master");
	// EVERY CONTROL OF AN OSCILLATOR IS ON ITS CARD (but the Poly switch, the furniture's): the card addresses all of them, with the on switch the head's.
	f.stage.selectSlotForTest(0);
	const auto addressed = f.card(0)->addressedParamsForTest();
	const std::set<fs::Param> on(addressed.begin(), addressed.end());
	for (size_t i = 0; i < static_cast<size_t>(fs::Param::kCount); ++i) {
		const auto p = static_cast<fs::Param>(i);
		CAPTURE(fs::kParamDescs[i].key);
		// no warp type reads a variation yet: nothing shows it.
		CHECK(on.count(p) == 1);
	}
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
	CHECK(stage.keysForTest().size() == 3);
	const size_t builds = stage.rebuildsForTest();
	stage.update(); // nothing moved: nothing is rebuilt
	stage.update();
	CHECK(stage.rebuildsForTest() == builds);
}


TEST_CASE("fm stage: the oscillator in front is an ordinary card that shows its kind's controls and nothing else; the routing and master controls always; every control shows in some state") {
	std::set<fs::Param> everShown;
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		for (int front = 0; front < 4; ++front) {
			for (const int kind : kCardKinds) {
				f.kind(front, kind + 1);
				feathers::ui::FmSourceCard* card = f.card(front);
				std::set<fs::Param> got;
				for (const fs::Param p : kCardParams) {
					visage::Frame* frame = card->widgetForTest(p);
					REQUIRE(frame != nullptr);
					if (frame->isVisible()) {
						got.insert(p);
					}
				}
				CAPTURE(front);
				CAPTURE(kind);
				CHECK(got == cardShows(kind));
				everShown.insert(got.begin(), got.end());
				// THE STAGE'S OWN KEYS ARE THE ROUTING AND MASTER, ALWAYS.
				std::set<std::string> stageKeys;
				for (const std::string& k : f.stage.visibleKeysForTest()) {
					stageKeys.insert(k);
				}
				CHECK(stageKeys == mixKeys());
			}
		}
	}
	CHECK(everShown.size() == kCardParams.size());
}

TEST_CASE("fm stage: the card's controls sit inside it and clear of one another, at the explore stage's size, the perform stage's and the editor's own narrow slot (375 px, stacked), in every kind") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 1072.0f, 560.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		CHECK(f.stage.compactForTest() == (w < 700.0f));
		for (int front = 0; front < 4; ++front) {
			for (const int kind : kCardKinds) {
				f.kind(front, kind + 1);
				feathers::ui::FmSourceCard* card = f.card(front);
				std::set<visage::Frame*> frames;
				for (const fs::Param p : kCardParams) {
					visage::Frame* frame = card->widgetForTest(p);
					if (frame != nullptr && frame->isVisible()) {
						frames.insert(frame);
					}
				}
				REQUIRE(frames.size() >= 2);
				const float open = card->laneHeightAt(0.0f);
				const std::vector<visage::Frame*> list(frames.begin(), frames.end());
				for (size_t i = 0; i < list.size(); ++i) {
					const visage::Bounds b = list[i]->bounds();
					CAPTURE(i);
					CAPTURE(kind);
					CHECK(b.x() >= 0.0f);
					CHECK(b.y() >= 0.0f);
					CHECK(b.right() <= static_cast<float>(card->width()) + 0.5f);
					CHECK(b.bottom() <= open + 0.5f);
					CHECK(b.width() > 0.0f);
					CHECK(b.height() > 0.0f);
					for (size_t j = i + 1; j < list.size(); ++j) {
						CAPTURE(j);
						CHECK(!b.overlaps(list[j]->bounds()));
					}
				}
			}
		}
	}
}

TEST_CASE("fm stage: the chain view's frame: the chain tabs down the left, the oscillator's chain (its own card first) beside them, the routing below, at every width") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		f.stage.selectSlotForTest(1);
		const visage::Bounds bar = f.stage.tabBarForTest().bounds();
		const visage::Bounds chain = f.stage.chainBoundsForTest();
		const visage::Bounds routing = f.stage.routingBoundsForTest();
		// THE BAR IS A COLUMN of the rack's own width, at the left edge, tall as the chain view above the routing, and it holds four tabs.
		CHECK(f.stage.tabBarForTest().isVisible());
		CHECK(bar.width() == doctest::Approx(feathers::ui::RackTabBar::kThickness));
		CHECK(bar.height() > bar.width());
		CHECK(f.stage.tabBarForTest().tabsForTest().size() == 4);
		CHECK(bar.right() <= chain.x());
		CHECK(bar.bottom() <= routing.y());
		CHECK(chain.bottom() <= routing.y());
		CHECK(chain.width() > 0.0f);
		CHECK(chain.height() >= 300.0f); // about a lane's card height (336): the routing block is what the rest goes to
		CHECK(chain.right() <= w);
		CHECK(routing.right() <= w);
		// THE SOURCE'S CARD IS THE CHAIN'S FIRST: shown, not held back, and as wide as any card.
		feathers::ui::ChainColumn* column = f.stage.columnForTest(1);
		REQUIRE(column != nullptr);
		CHECK(column->hiddenLead() == 0);
		feathers::ui::FmSourceCard* card = f.card(1);
		CHECK(card->isVisible());
		CHECK(card->width() >= 190.0f);
		CHECK(card->bounds().right() <= column->bounds().right() + 1.0f);
		// NO CONTROL IS HIDDEN BY THE NARROW SLOT: the same stage keys and the same card controls are on show at 375 px as wide.
		const std::vector<std::string> keys = f.stage.visibleKeysForTest();
		CHECK(std::set<std::string>(keys.begin(), keys.end()) == mixKeys());
		std::set<fs::Param> got;
		for (const fs::Param p : kCardParams) {
			if (card->widgetForTest(p)->isVisible()) {
				got.insert(p);
			}
		}
		CHECK(got == cardShows(f.stage.kindForTest(1) - 1));
	}
}

TEST_CASE("fm stage: a warp's amount is greyed exactly where the engine hears nothing: Off, no lane to hear, an empty lane, and PM into a Noise") {
	FmFixture f;
	const auto set = [&](size_t lane, size_t warp, int type, int input) {
		const size_t at = static_cast<size_t>(fs::Param::Warp1Type) + 4 * warp;
		f.head.setSource(lane, static_cast<fs::Param>(at), type);
		f.head.setSource(lane, static_cast<fs::Param>(at + 2), input);
	};
	for (int receiver = 0; receiver < 4; ++receiver) {
		for (const int kind : { 1, 2, 3, static_cast<int>(fs::Kind::Sample) + 1 }) { // setKind's numbering: the kind plus one
			for (const bool nextThere : { true, false }) {
				for (int k = 0; k < 4; ++k) {
					f.kind(k, k == receiver ? kind : 1);
				}
				if (receiver < 3 && !nextThere) {
					f.kind(receiver + 1, 0);
				}
				for (int type = 0; type < fs::kWarpTypeCount; ++type) {
					set(static_cast<size_t>(receiver), 0, type, fs::kWarpSourceNormal);
					set(static_cast<size_t>(receiver), 1, type, fs::kWarpSourceNone);
					f.stage.update();
					feathers::ui::FmSourceCard* card = f.card(receiver);
					const bool bends = fs::kWarpTypes[type].route == fs::WarpRoute::Phase;
					// A PHASE WARP BENDS A CYCLE: a Noise (setKind 2) has none, and a Sample's read is not one. A route reaches a Sample as it reaches a Basic slot.
					const bool sampleKind = kind == static_cast<int>(fs::Kind::Sample) + 1;
					const bool live = bends ? kind != 2 && !sampleKind : type != 0 && receiver < 3 && nextThere && !(kind == 2 && type == 1);
					CAPTURE(receiver);
					CAPTURE(kind);
					CAPTURE(nextThere);
					CAPTURE(type);
					CHECK(card->warpAmountLiveForTest(0) == live);
					CHECK(card->warpAmountForTest(0)->enabled() == live);
					CHECK(card->warpAmountLiveForTest(1) == (bends && kind != 2 && !sampleKind)); // no input: only a warp that needs none is heard
				}
			}
		}
	}
}

TEST_CASE("fm stage: a warp's box offers each type with the lanes it can hear, one pick writes the type and the input, and a Noise is offered no PM") {
	FmFixture f;
	const auto field = [&](size_t lane, fs::Param p) { return static_cast<int>(std::lround(f.head.lane(lane)->fieldAt(f.head.source(lane), static_cast<size_t>(p)))); };
	const auto names = [](const visage::PopupMenu& menu) {
		std::vector<std::string> out;
		for (const visage::PopupMenu& row : menu.options()) {
			out.push_back(row.name().toUtf8());
		}
		return out;
	};
	const auto holds = [](const std::vector<std::string>& rows, const std::string& what) {
		return std::any_of(rows.begin(), rows.end(), [&](const std::string& r) { return r.find(what) != std::string::npos; });
	};
	for (int k = 0; k < 4; ++k) {
		f.kind(k, 1);
	}
	f.stage.update();
	feathers::ui::FmWarpBox* box = f.card(0)->warpBoxForTest(0);
	CHECK(box->readout() == "Off");
	CHECK(box->live());
	const visage::PopupMenu menu = box->menu();
	REQUIRE(menu.options().size() == static_cast<size_t>(fs::kWarpTypeCount)); // Off, the three routes and the phase warps
	CHECK(std::string(fs::kWarpTypes[4].name) == "Bend");
	CHECK(menu.options()[4].options().empty()); // a phase warp is one pick: no source under it
	const std::vector<std::string> pm = names(menu.options()[1]);
	CHECK(pm.size() == 5); // Normal (B), B, C, D, None
	CHECK(holds(pm, "Normal (lane B)"));
	CHECK(holds(pm, "Lane D"));
	CHECK(!holds(pm, "Lane A"));
	box->pick(3 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceLaneA + 2); // RM from C
	f.head.lane(0)->drain();
	CHECK(field(0, fs::Param::Warp1Type) == 3);
	CHECK(field(0, fs::Param::Warp1In) == fs::kWarpSourceLaneA + 2);
	CHECK(box->readout() == "RM from C");
	box->pick(1 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceNormal);
	CHECK(box->readout() == "PM from next");
	box->pick(0);
	f.head.lane(0)->drain();
	CHECK(field(0, fs::Param::Warp1Type) == 0);
	CHECK(field(0, fs::Param::Warp1In) == fs::kWarpSourceNormal); // Off keeps the input
	// A PHASE WARP leaves the input as it was and names none.
	box->pick(1 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceLaneA + 3);
	box->pick(4 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceLaneA + 3);
	f.head.lane(0)->drain();
	CHECK(field(0, fs::Param::Warp1Type) == 4);
	CHECK(field(0, fs::Param::Warp1In) == fs::kWarpSourceLaneA + 3);
	CHECK(box->readout() == "Bend");
	// LANE C HEARS ONLY D; LANE D NOBODY, and is offered the phase warps alone.
	feathers::ui::FmWarpBox* c = f.card(2)->warpBoxForTest(0);
	CHECK(names(c->menu().options()[2]).size() == 3); // Normal (D), D, None
	CHECK(f.card(3)->warpBoxForTest(0)->live());
	CHECK(f.card(3)->warpBoxForTest(0)->menu().options().size() == static_cast<size_t>(fs::kWarpTypeCount) - 3);
	// A NOISE HAS NO PHASE: PM is not offered.
	f.kind(0, 2);
	f.stage.update();
	const visage::PopupMenu noisy = f.card(0)->warpBoxForTest(0)->menu();
	CHECK(noisy.options().size() == 3); // Off, AM, RM
	CHECK(!holds(names(noisy), "Bend"));
	CHECK(!holds(names(noisy), "PM"));
}

TEST_CASE("fm stage: a source of the strip armed in the editor routes onto a warp's amount on the card, by the same drag as anywhere") {
	FmFixture f;
	fr::kContainerOps.setOuterGate(f.head.storage, ParamBridge::outerGateOver(&f.bridge, f.head.id));
	f.kind(1, 1);
	f.head.setSource(0, fs::Param::Warp1Type, 1);
	f.stage.update();
	const DeviceInstanceId lfo = f.bridge.rackDeviceAt(f.bridge.addRackDevice("LFO"));
	REQUIRE(lfo != kNoInstance);
	const device::Source source = device::Source::output(lfo, 0);
	f.mod.focus(source);
	f.mod.arm(true);
	Knob* amount = f.card(0)->warpAmountForTest(0);
	// THE AMOUNT SITS IN ITS WARP CELL with the face at the left: press on the face.
	const visage::Bounds b = amount->bounds();
	const float fx = amount->faceDiameter() * 0.5f, fy = b.height() * 0.5f;
	amount->processMouseDown(at(fx, fy));
	amount->processMouseDrag(at(fx, fy - Knob::kDragRange * 0.25f));
	amount->processMouseUp(at(fx, fy - Knob::kDragRange * 0.25f));
	f.head.lane(0)->drain();
	const auto control = device::Destination::control(f.head.source(0), static_cast<size_t>(fs::Param::Warp1Amount));
	CHECK(f.head.lane(0)->routeAmount(source.asOuter(), control) > 0.1f);
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Warp1Amount)) == 0.0f); // the drag routed, it did not set
	f.mod.arm(false);
}

TEST_CASE("fm stage: a press on a chain tab brings that oscillator in front: its card shows, the others' do not") {
	FmFixture f;
	CHECK(f.stage.selectedSlotForTest() == 0);
	feathers::ui::RackTabBar& bar = f.stage.tabBarForTest();
	CHECK(bar.raised(0));
	bar.pressForTest(bar.tabCentre(2));
	CHECK(f.stage.selectedSlotForTest() == 2);
	CHECK(bar.raised(2));
	CHECK(!bar.raised(0));
	// C is Noise by default: its colour shows, A's shapes do not.
	feathers::ui::FmSourceCard* c = f.card(2);
	CHECK(c->widgetForTest(fs::Param::Color)->isVisible());
	CHECK(!c->widgetForTest(fs::Param::Sine)->isVisible());
	CHECK(f.stage.columnForTest(2)->isVisible());
	CHECK(!f.stage.columnForTest(0)->isVisible());
	bar.pressForTest(bar.tabCentre(0));
	CHECK(f.stage.selectedSlotForTest() == 0);
	CHECK(f.stage.columnForTest(0)->isVisible());
	CHECK(f.card(0)->widgetForTest(fs::Param::Sine)->isVisible());
}

TEST_CASE("fm stage: a wave picture draws the series of the shapes its source's controls mix") {
	FmFixture f;
	constexpr int kPoints = 400;
	// DEFAULT: a sine, two cycles.
	const std::vector<float> sine = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	REQUIRE(sine.size() == static_cast<size_t>(kPoints));
	for (int i = 0; i < kPoints; ++i) {
		CAPTURE(i);
		CHECK(std::abs(sine[static_cast<size_t>(i)] - static_cast<float>(std::sin(2.0 * kPi * 2.0 * i / kPoints))) < 2.0e-3f);
	}
	// B'S PICTURE IS B'S: a triangle alone is the series (8 / pi^2) sum (-1)^((k-1)/2) sin(k x) / k^2 over the odd k.
	f.head.setSource(1, fs::Param::Sine, 0.0);
	f.head.setSource(1, fs::Param::Triangle, 1.0);
	const std::vector<float> tri = f.card(1)->pictureForTest()->samplesForTest(kPoints);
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
	const std::vector<float> still = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	CHECK(std::equal(sine.begin(), sine.end(), still.begin()));
}

TEST_CASE("fm stage: the four pitch boxes of the card: Oct and Semi snap to whole numbers by drag, Coarse and Fine are continuous, every one is a modulation target, and they stand in two rows of compact boxes in the card, the ratio and the Stack beside and under them") {
	FmFixture f;
	f.kind(0, 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	const auto field = [&](fs::Param p) { return f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(p)); };
	feathers::ui::ValueBox* boxes[4] = { nullptr, nullptr, nullptr, nullptr };
	const fs::Param params[4] = { fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine };
	const char* names[4] = { "Oct", "Semi", "Coarse", "Fine" };
	for (int i = 0; i < 4; ++i) {
		boxes[i] = card->pitchBoxForTest(static_cast<size_t>(i));
		REQUIRE(boxes[i] != nullptr);
		CHECK(card->widgetForTest(params[i])->isVisible()); // the outlined cell that holds it
		CHECK(boxes[i]->label() == names[i]);
	}
	// TWO ROWS: Oct and Semi (with the ratio cell), then Coarse and Fine; each box 18 high and wide enough for its caption and number, in the left column, inside the card.
	// ONE OUTLINED CELL A ROW (as the ratio and the stack are): [Oct | Semi] over [Coarse | Fine], the boxes side by side inside each.
	visage::Frame* upper = card->widgetForTest(fs::Param::PitchOct);
	visage::Frame* lower = card->widgetForTest(fs::Param::Coarse);
	CHECK(upper == card->widgetForTest(fs::Param::PitchSemi));
	CHECK(lower == card->widgetForTest(fs::Param::Fine));
	CHECK(upper != lower);
	CHECK(boxes[1]->y() == doctest::Approx(boxes[0]->y()));
	CHECK(boxes[3]->y() == doctest::Approx(boxes[2]->y()));
	CHECK(lower->y() > upper->bounds().bottom() - 0.5f);
	CHECK(boxes[1]->x() >= boxes[0]->bounds().right() - 0.5f);
	CHECK(boxes[3]->x() >= boxes[2]->bounds().right() - 0.5f);
	for (visage::Frame* cell : { upper, lower }) {
		CHECK(cell->height() == doctest::Approx(feathers::ui::FmSourceCard::kBoxHeight));
		CHECK(cell->bounds().bottom() <= card->warpCellForTest(0)->y() + 0.5f); // the warps stand under the pitch rows, as in the rack
		CHECK(cell->bounds().right() <= card->width() + 0.5f);
	}
	for (int i = 0; i < 4; ++i) {
		CHECK(boxes[i]->width() >= 50.0f);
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
	const char* key = fr::kParamDescs[static_cast<size_t>(fr::Param::Master)].key;
	Knob* knob = f.stage.knobForTest(key);
	REQUIRE(knob != nullptr);
	const visage::Bounds b = knob->bounds();
	const float cx = b.width() * 0.5f;
	const float cy = Knob::kDiameter * 0.5f;
	knob->processMouseDown(at(cx, cy));
	knob->processMouseDrag(at(cx, cy + Knob::kDragRange * 0.5f));
	knob->processMouseUp(at(cx, cy + Knob::kDragRange * 0.5f));
	CHECK(std::abs(f.head.rack(fr::Param::Master) - 0.5) < 1.0e-6);
	// A LANE'S SOURCE TOO: its level, on its card, through the lane's own host.
	Knob* level = dynamic_cast<Knob*>(f.card(0)->widgetForTest(fs::Param::Level));
	REQUIRE(level != nullptr);
	const visage::Bounds lb = level->bounds();
	level->processMouseDown(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f));
	level->processMouseDrag(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f + Knob::kDragRange * 0.5f));
	level->processMouseUp(at(lb.width() * 0.5f, Knob::kDiameter * 0.5f + Knob::kDragRange * 0.5f));
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.5).epsilon(1.0e-3));
}

TEST_CASE("fm stage: a lane's chain follows the record: no source says so, and a source put back is edited") {
	FmFixture f;
	const DeviceInstanceId first = f.head.source(0);
	REQUIRE(first != kNoInstance);
	CHECK(f.stage.sourceForTest(0) == first);
	const size_t builds = f.stage.rebuildsForTest();
	// THE LANE LOSES ITS SOURCE: the stage says so, and the chain has no source card.
	f.head.lane(0)->removeDevice(first);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.stage.rebuildsForTest() == builds + 1);
	CHECK(f.stage.sourceForTest(0) == kNoInstance);
	CHECK(f.stage.kindForTest(0) == 0);
	CHECK(f.stage.keysForTest().size() == 3);
	// A SOURCE ADDED: its card is back in the chain, on the new device, and a write lands on it.
	const DeviceInstanceId second = f.head.lane(0)->addDevice(fs::kTraits.tag);
	REQUIRE(second != kNoInstance);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.stage.rebuildsForTest() == builds + 2);
	CHECK(f.stage.sourceForTest(0) == second);
	CHECK(f.stage.keysForTest().size() == 3);
	f.head.setSource(0, fs::Param::Level, 0.25);
	CHECK(f.head.lane(0)->fieldAt(second, static_cast<size_t>(fs::Param::Level)) == doctest::Approx(0.25));
}

TEST_CASE("fm stage: the Oscillator card has the standard head (name, on switch, slot menu), and the head's remove deletes it from the lane") {
	FmFixture f;
	const DeviceInstanceId source = f.head.source(0);
	feathers::ui::FmSourceCard* card = f.card(0);
	feathers::ui::ChainColumn* column = f.stage.columnForTest(0);
	CHECK(card->titleForTest() == fs::kTraits.name);
	// THE ON SWITCH IN THE HEAD writes the source's Enabled.
	const visage::Bounds sw = card->enableBounds();
	REQUIRE(sw.width() > 0.0f);
	card->processMouseDown(at(sw.x() + sw.width() * 0.5f, sw.y() + sw.height() * 0.5f));
	f.head.lane(0)->drain();
	CHECK(f.head.lane(0)->fieldAt(source, static_cast<size_t>(fs::Param::Enabled)) == 0.0f);
	// THE THREE DOTS: bound by the column, and a press on them asks for the menu.
	REQUIRE(card->hasSlotMenu());
	int asked = 0;
	const std::function<void()> bound = card->onSlotMenu;
	card->onSlotMenu = [&asked] { ++asked; };
	const visage::Bounds dots = card->slotMenuBoundsForTest();
	card->processMouseDown(at(dots.x() + dots.width() * 0.5f, dots.y() + dots.height() * 0.5f));
	CHECK(asked == 1);
	card->onSlotMenu = bound;
	// THAT MENU OFFERS REMOVE, and it removes the device from the lane.
	bool offered = false;
	for (const auto& option : column->slotOptionsFor(source)) {
		offered = offered || (option.verb == feathers::ui::ChainColumn::SlotVerb::Remove && option.enabled);
	}
	REQUIRE(offered);
	REQUIRE(column->slotChoiceForTest(source, feathers::ui::ChainColumn::SlotVerb::Remove));
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.head.lane(0)->chainLength() == 0);
	CHECK(f.stage.sourceForTest(0) == kNoInstance);
}

TEST_CASE("fm card: the Oscillator's stack is one joined cell of three boxes under the pitch rows (Stack, Detune, Spread) that read the row's keys, grey with Poly off, and show only for Basic Shapes and Wavetable; the stereo gates follow Poly") {
	FmFixture f;
	feathers::ui::FmSourceCard* card = f.card(0);
	for (size_t i = 0; i < 3; ++i) {
		REQUIRE(card->stackBoxForTest(i) != nullptr);
	}
	const fs::Param keys[3] = { fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread };
	f.head.setSource(0, fs::Param::StackCount, 4.0);
	f.head.setSource(0, fs::Param::StackDetune, 23.0);
	f.head.setSource(0, fs::Param::StackSpread, 0.5);
	f.head.lane(0)->drain();
	f.stage.update();
	card = f.card(0);
	const double want[3] = { 4.0, 23.0, 0.5 };
	for (size_t i = 0; i < 3; ++i) {
		CAPTURE(i);
		feathers::ui::ValueBox* k = card->stackBoxForTest(i);
		CHECK(k->isVisible());
		CHECK(k->enabled());
		CHECK(std::abs(k->control().value() - want[i]) < 1.0e-6);
		// ONE JOINED CELL holds the three, side by side inside it and none over another; the cell is in the card, under the pitch rows.
		visage::Frame* cell = card->frameOfForTest(static_cast<size_t>(keys[i]));
		REQUIRE(cell != nullptr);
		CHECK(cell == card->frameOfForTest(static_cast<size_t>(keys[0])));
		CHECK(cell->x() >= 0.0f);
		CHECK(cell->x() + cell->width() <= card->width() + 0.5f);
		CHECK(cell->y() + cell->height() <= card->height() + 0.5f);
		CHECK(k->x() + k->width() <= cell->width() + 0.5f);
		CHECK(k->height() == doctest::Approx(feathers::ui::FmSourceCard::kBoxHeight - 2.0f)); // inside the cell's outline
		if (i > 0) {
			CHECK(k->x() >= card->stackBoxForTest(i - 1)->x() + card->stackBoxForTest(i - 1)->width() - 0.5f);
		}
		CHECK(cell->y() >= card->widgetForTest(fs::Param::Fine)->y() + card->widgetForTest(fs::Param::Fine)->height() - 0.5f); // under the pitch row
	}
	// THE STACK IS PLAYED WITH POLY OFF TOO (the lane renders it in the voice kernel either way): its three boxes stay live.
	f.head.setSource(0, fs::Param::Poly, 0.0);
	f.head.lane(0)->drain();
	f.stage.update();
	card = f.card(0);
	for (size_t i = 0; i < 3; ++i) {
		CHECK(card->stackBoxForTest(i)->enabled());
	}
	CHECK(!dynamic_cast<feathers::ui::Knob*>(card->widgetForTest(fs::Param::Level))->control()->display().stereo); // Poly off: one voice row, so no ear dots
	for (const fs::Param p : { fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::Level, fs::Param::Warp1Amount, fs::Param::Warp2Amount }) {
		CHECK(card->stereoDestinationForTest(static_cast<size_t>(p)) == false); // the shape handles and the warp Amounts follow Level's gate
	}
	f.head.setSource(0, fs::Param::Poly, 1.0);
	f.head.lane(0)->drain();
	f.stage.update();
	card = f.card(0);
	for (size_t i = 0; i < 3; ++i) {
		CHECK(card->stackBoxForTest(i)->enabled());
	}
	for (const fs::Param p : { fs::Param::Sine, fs::Param::Triangle, fs::Param::Saw, fs::Param::Square, fs::Param::Level }) {
		CHECK(card->stereoDestinationForTest(static_cast<size_t>(p)) == true); // the shape handles follow Level's gate
	}
	// A WARP'S AMOUNT IS TWO-EARED ONLY AS A SHAPING WARP: Off and the routed types (PM, AM, RM) take one depth, Bend and the rest of the phase and edge warps an ear each.
	for (const size_t slot : { size_t { 0 }, size_t { 1 } }) {
		const fs::Param type = slot == 0 ? fs::Param::Warp1Type : fs::Param::Warp2Type;
		const fs::Param amount = slot == 0 ? fs::Param::Warp1Amount : fs::Param::Warp2Amount;
		for (const int t : { 0, 1, 2, 3, 4, 11, 14, 15 }) {
			f.head.setSource(0, type, static_cast<double>(t));
			f.head.lane(0)->drain();
			f.stage.update();
			card = f.card(0);
			CAPTURE(slot);
			CAPTURE(t);
			CHECK(card->stereoDestinationForTest(static_cast<size_t>(amount)) == (t >= 4));
		}
		f.head.setSource(0, type, 0.0);
	}

	REQUIRE(dynamic_cast<feathers::ui::Knob*>(card->widgetForTest(fs::Param::Level)) != nullptr);
	CHECK(dynamic_cast<feathers::ui::Knob*>(card->widgetForTest(fs::Param::Level))->control()->display().stereo); // Poly on, in a lane: a stereo destination
	// ONLY A BASIC SHAPES PLAYS ONE.
	FmFixture noise;
	noise.kind(0, 2);
	card = noise.card(0);
	CHECK(!card->widgetForTest(fs::Param::StackCount)->isVisible());
}

TEST_CASE("fm stage: a lane holding an oscillator offers and takes no second one; empty, it offers one and an Oscillator added sounds as the lane's") {
	FmFixture f;
	f.stage.selectSlotForTest(0);
	feathers::ui::ChainColumn* a = f.stage.columnForTest(0);
	REQUIRE(a != nullptr);
	const auto offers = [&] {
		bool out = false;
		for (const device::Descriptor* d : a->addable()) {
			out = out || device::sameTag(d->traits.tag, fs::kTraits.tag);
		}
		return out;
	};
	CHECK_FALSE(offers());
	CHECK(a->addDevice(fs::kTraits.tag) == kNoInstance);
	CHECK(f.head.lane(0)->chainLength() == 1);
	CHECK(a->addDevice("clip") != kNoInstance); // an effect is still offered and taken
	REQUIRE(a->removeDevice(f.head.source(0)));
	f.head.lane(0)->drain();
	f.stage.update();
	a = f.stage.columnForTest(0);
	REQUIRE(a != nullptr);
	CHECK(offers());
	const DeviceInstanceId back = a->addDevice(fs::kTraits.tag);
	REQUIRE(back != kNoInstance);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(f.stage.sourceForTest(0) == back);
}

TEST_CASE("fm stage: the Oscillator card's content starts at the top of the card, under no head that is not there, in every kind") {
	FmFixture f;
	for (int kind = 1; kind <= 3; ++kind) {
		CAPTURE(kind);
		f.kind(0, kind);
		feathers::ui::FmSourceCard* card = f.card(0);
		REQUIRE(card->bodyLeft() > 0.0f); // the head is down the side here
		visage::Frame* top = card->widgetForTest(fs::Param::Kind);
		REQUIRE(top != nullptr);
		CHECK(top->y() == doctest::Approx(feathers::ui::FmSourceCard::kTopPad));
	}
}

TEST_CASE("fm stage: the editor's tick alone refreshes the lane's cards: a picked warp makes its Amount live, and a changed kind re-lays the card") {
	FmFixture f;
	f.kind(1, 1);
	feathers::ui::FmSourceCard* card = f.card(0); // built and laid out once; from here only the stage's own tick
	REQUIRE(!card->warpAmountForTest(0)->enabled());
	card->warpBoxForTest(0)->pick(1 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceNormal);
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(card->warpAmountForTest(0)->enabled());
	f.head.setSource(0, fs::Param::Kind, 1); // Noise
	f.head.lane(0)->drain();
	f.stage.update();
	CHECK(card->widgetForTest(fs::Param::Color)->isVisible());
	CHECK(!card->widgetForTest(fs::Param::Level)->bounds().overlaps(card->widgetForTest(fs::Param::Color)->bounds()));
	CHECK(!card->widgetForTest(fs::Param::Sine)->isVisible());
	CHECK(!card->warpAmountForTest(0)->enabled()); // PM into a Noise is heard by nothing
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


TEST_CASE("fm stage: the oscillator's chain is where a device is added after a source: the one in front is a row of its cards, the source's own first, and an add lands after the source, in that lane alone") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		f.stage.selectSlotForTest(0);
		CHECK(f.mod.childCountForTest() == 4u); // each lane's state follows the editor's, as a rack chain's does
		ChainColumn* a = f.stage.columnForTest(0);
		REQUIRE(a != nullptr);
		CHECK(a->isVisible());
		CHECK(f.stage.columnForTest(1) == nullptr); // only the one in front is built
		CHECK(a->deviceCount() == 1);
		CHECK(a->cardOf(f.head.source(0)) != nullptr);
		CHECK(a->hiddenLead() == 0); // the source's card is the first of the chain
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


TEST_CASE("fm stage: the four shape handles stand on the plot at their proportions, a press in a quarter takes that quarter's handle to the pointer, and the card draws no shape knob beside it") {
	FmFixture f;
	feathers::ui::FmSourceCard* card = f.card(0);
	FmWavePicture* picture = card->pictureForTest();
	REQUIRE(picture != nullptr);
	REQUIRE(picture->isVisible());
	const float w = picture->width();
	const float h = picture->height();
	REQUIRE(w > 100.0f);
	REQUIRE(h >= 30.0f);
	// NO KNOB LIST: the shapes are the plot's, the card draws no knob for them.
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
TEST_CASE("fm stage: with a source armed a drag in a wave picture's quarter sets that shape's amount, not its value, and no other shape's") {
	FmFixture f;
	fr::kContainerOps.setOuterGate(f.head.storage, ParamBridge::outerGateOver(&f.bridge, f.head.id));
	f.stage.update();
	const DeviceInstanceId lfo = f.bridge.rackDeviceAt(f.bridge.addRackDevice("LFO"));
	REQUIRE(lfo != kNoInstance);
	const device::Source source = device::Source::output(lfo, 0);
	feathers::ui::FmWavePicture* picture = f.card(0)->pictureForTest();
	CHECK_FALSE(picture->modPlanForTest(2).halo);
	f.mod.focus(source);
	f.mod.arm(true);
	(void)f.card(0);
	CHECK(picture->modPlanForTest(2).halo);
	const float x = picture->width() * 0.625f; // the third quarter: Saw
	picture->processMouseDown(at(x, 40.0f));
	picture->processMouseDrag(at(x, 40.0f - Knob::kRouteDragRange * 0.25f));
	picture->processMouseUp(at(x, 40.0f - Knob::kRouteDragRange * 0.25f));
	f.head.lane(0)->drain();
	const auto amountOf = [&](fs::Param p) { return f.head.lane(0)->routeAmount(source.asOuter(), device::Destination::control(f.head.source(0), static_cast<size_t>(p))); };
	CHECK(std::abs(amountOf(fs::Param::Saw) - 0.65f) < 1.0e-4f); // the knob's seed, 0.4, and a quarter of its travel up
	for (const fs::Param other : { fs::Param::Sine, fs::Param::Triangle, fs::Param::Square }) {
		CHECK(amountOf(other) == 0.0f);
	}
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Saw)) == 0.0f);
	f.mod.arm(false);
	// AND UNARMED THE SAME DRAG SETS THE VALUE AGAIN.
	picture->processMouseDown(at(x, 8.0f));
	picture->processMouseUp(at(x, 8.0f));
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Saw)) == 1.0f);
	CHECK(std::abs(amountOf(fs::Param::Saw) - 0.65f) < 1.0e-4f);
}

TEST_CASE("fm stage: a modulated shape handle stays at its value, its dot stands at the modulated level, and its stroke runs from one to the other") {
	FmFixture f;
	f.head.setSource(0, fs::Param::Saw, 0.2);
	rack::InnerChain* lane = fr::laneOf(f.head.storage, 0);
	lane->prepare(48000.0, 512);
	const auto saw = device::Destination::control(f.head.source(0), static_cast<size_t>(fs::Param::Saw));
	lane->bridge()->setRouteAmount(device::Source::core(0), saw, 0.5f);
	lane->engine().setMacro(0, 1.0f);
	std::vector<float> l(512), r(512);
	feathers::ui::FmWavePicture* picture = f.card(0)->pictureForTest();
	for (int i = 0; i < 4; ++i) {
		lane->process(l.data(), r.data(), 512);
	}
	CHECK(picture->refresh()); // the modulation alone asks for a repaint
	CHECK_FALSE(picture->refresh());
	const float span = picture->height() - 16.0f; // the plot's margin, 8 above and below
	const auto y = [&](double v) { return 8.0f + span * static_cast<float>(1.0 - v); };
	const feathers::ui::ModHandlePlan plan = picture->modPlanForTest(2);
	REQUIRE(plan.axes.size() == 1);
	const feathers::ui::ModAxisPlan& a = plan.axes.front();
	REQUIRE(a.hasDot);
	CHECK(std::abs(a.dot - y(0.7)) < 0.05f);
	CHECK(std::abs(picture->handlePosition(2).y - y(0.2)) < 0.05f);
	REQUIRE(a.hasStroke);
	CHECK(std::abs(a.strokeLo - y(0.7)) < 0.05f);
	CHECK(std::abs(a.strokeHi - y(0.2)) < 0.05f);
	CHECK_FALSE(picture->modPlanForTest(0).axes.front().hasDot);
}

/// A mono 32-bit float WAV at 48 kHz.
static void writeWavForCapture(const std::string& path, const std::vector<float>& samples) {
	std::FILE* f = std::fopen(path.c_str(), "wb");
	REQUIRE(f != nullptr);
	const auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
	const auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
	const auto bytes = static_cast<uint32_t>(samples.size() * 4);
	std::fwrite("RIFF", 1, 4, f);
	u32(36 + bytes);
	std::fwrite("WAVEfmt ", 1, 8, f);
	u32(16);
	u16(3);
	u16(1);
	u32(48000);
	u32(192000);
	u16(4);
	u16(32);
	std::fwrite("data", 1, 4, f);
	u32(bytes);
	std::fwrite(samples.data(), 4, samples.size(), f);
	std::fclose(f);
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
		int mod = 0;             // 1: two shapes of A modulated; 2: and a source armed
		int table = -1;          // A's Oscillator swapped for a Wavetable on this built-in table (kImportedTable: a table imported from a WAV written here)
		float position = 0.4f;
	};
	const int imported = feathers::fx::fmsource::kImportedTable;
	const std::array<Shot, 14> shots { {
	    { "fm_stage_table", 866, 534, 0, { 1, 1, 2, 3 }, 0, 5 },
	    { "fm_stage_table_narrow", 375, 538, 0, { 1, 1, 2, 3 }, 0, 5 },
	    { "fm_stage_table_shapes", 866, 534, 0, { 1, 1, 2, 3 }, 0, 0, 0.55f },
	    { "fm_stage_table_formant", 866, 534, 0, { 1, 1, 2, 3 }, 0, 8, 0.3f },
	    { "fm_stage_table_imported", 866, 534, 0, { 1, 1, 2, 3 }, 0, imported, 0.5f },
	    { "fm_stage_table_mod", 866, 534, 0, { 1, 1, 2, 3 }, 1, 8, 0.3f },
	    { "fm_stage_mod", 866, 534, 0, { 1, 1, 2, 3 }, 1 },
	    { "fm_stage_armed", 866, 534, 0, { 1, 1, 2, 3 }, 2 },
	    { "fm_stage", 866, 534, 0, { 1, 1, 2, 3 } },
	    { "fm_stage_two", 866, 534, 0, { 1, 1, 2, 3 } }, // two cards in lane A: the Oscillator, then an EQ
	    { "fm_stage_c", 866, 534, 2, { 1, 1, 2, 3 } },
	    { "fm_stage_narrow", 375, 538, 0, { 1, 1, 2, 3 } },
	    { "fm_stage_narrow_d", 375, 538, 3, { 1, 1, 2, 3 } },
	    { "fm_stage_off", 866, 534, 0, { 1, 0, 2, 3 } },
	} };
	for (const Shot& s : shots) {
		visage::ApplicationEditor editor;
		editor.setBounds(0.0f, 0.0f, static_cast<float>(s.w), static_cast<float>(s.h));
		// FEATHERS_FM_CAPTURE_SCALE (1.75: the user's display) draws the same stage at that scale, the picture `scale` times as large.
		const char* scaleText = std::getenv("FEATHERS_FM_CAPTURE_SCALE");
		const float scale = scaleText != nullptr ? static_cast<float>(std::atof(scaleText)) : 1.0f;
		editor.setDpiScale(scale);
		const int pixelsW = static_cast<int>(std::lround(static_cast<float>(s.w) * scale));
		editor.setWindowless(s.w, s.h); // logical size: the capture comes back `scale` times as large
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
		head.setSource(0, fs::Param::Warp1Type, 1);
		head.setSource(0, fs::Param::Warp1Amount, 0.3);
		head.setSource(0, fs::Param::Warp2Type, 11); // Fold: its Variation (bias) shows in the cell
		head.setSource(0, fs::Param::Warp2Amount, 0.5);
		head.setSource(0, fs::Param::Warp2Var, 0.4);
		head.setSource(0, fs::Param::StackCount, 3.0); // the stack's parts show as faint copies on the picture
		head.setSource(0, fs::Param::StackDetune, 40.0);
		for (size_t i = 0; i < 4; ++i) {
			head.setKind(i, s.kind[i]);
		}
		stage.update();
		if (std::string(s.name) == "fm_stage_two") {
			REQUIRE(head.lane(0)->addDevice(feathers::fx::eq::kTraits.tag) != kNoInstance);
			head.lane(0)->drain();
			stage.update();
		}
		DeviceInstanceId tableId = kNoInstance;
		if (s.table >= 0) {
			head.setKind(0, 4); // the Oscillator's Wavetable kind
			head.lane(0)->drain();
			stage.update();
			const DeviceInstanceId id = head.source(0);
			REQUIRE(id != kNoInstance);
			tableId = id;
			if (s.table == imported) {
				// 24 frames: each a sine whose partial count grows with the frame, so the surface has a shape to show.
				const std::string path = std::filesystem::temp_directory_path().string() + "/fm_capture_table.wav";
				std::vector<float> frames(24 * 2048);
				for (size_t f = 0; f < 24; ++f) {
					for (size_t i = 0; i < 2048; ++i) {
						const double turn = static_cast<double>(i) / 2048.0;
						double v = 0.0;
						for (size_t k = 1; k <= 1 + f / 3; ++k) {
							v += std::sin(2.0 * kPi * turn * static_cast<double>(k)) / static_cast<double>(k);
						}
						frames[f * 2048 + i] = static_cast<float>(0.5 * v);
					}
				}
				writeWavForCapture(path, frames);
				head.lane(0)->drain();
				stage.update();
				auto* card = dynamic_cast<feathers::ui::FmSourceCard*>(stage.columnForTest(0)->cardOf(id));
				REQUIRE(card != nullptr);
				REQUIRE(card->importTable(path));
				std::filesystem::remove(path);
			}
			else {
				head.lane(0)->setField(id, static_cast<size_t>(feathers::fx::fmsource::Param::Table), static_cast<float>(s.table));
			}
			head.lane(0)->setField(id, static_cast<size_t>(feathers::fx::fmsource::Param::Position), s.position);
			head.lane(0)->drain();
			stage.update();
		}
		stage.selectSlotForTest(s.front);
		stage.update();
		if (s.mod > 0 && tableId != kNoInstance) {
			rack::InnerChain* lane = fr::laneOf(head.storage, 0);
			lane->prepare(48000.0, 512);
			lane->bridge()->setRouteAmount(device::Source::core(0), device::Destination::control(tableId, static_cast<size_t>(feathers::fx::fmsource::Param::Position)), 0.5f);
			lane->engine().setMacro(0, 0.8f);
			std::vector<float> l(512), r(512);
			for (int i = 0; i < 4; ++i) {
				lane->process(l.data(), r.data(), 512);
			}
			stage.update();
		}
		else if (s.mod > 0) {
			rack::InnerChain* lane = fr::laneOf(head.storage, 0);
			lane->prepare(48000.0, 512);
			const auto shape = [&](fs::Param p) { return device::Destination::control(head.source(0), static_cast<size_t>(p)); };
			lane->bridge()->setRouteAmount(device::Source::core(0), shape(fs::Param::Saw), -0.4f);
			lane->bridge()->setRouteAmount(device::Source::core(0), shape(fs::Param::Triangle), 0.5f);
			lane->engine().setMacro(0, 0.8f);
			std::vector<float> l(512), r(512);
			for (int i = 0; i < 4; ++i) {
				lane->process(l.data(), r.data(), 512);
			}
			if (s.mod == 2) {
				stage.laneModForTest(0).focus(ui::macroSourceAt(0));
				stage.laneModForTest(0).arm(true);
			}
			stage.update();
		}
		for (int i = 0; i < 6; ++i) {
			editor.redrawAll();
			editor.drawWindow();
		}
		const visage::Screenshot& shot = editor.takeScreenshot();
		REQUIRE(shot.width() == pixelsW);
		shot.save(std::string(dir) + "/" + s.name + ".png");
		editor.removeChild(&stage);
	}
}
// ---- THE FOOTER'S WAVE SCOPE: drawn only under an engine whose cycle it shows ------------------------------------------------------------------------

#include "plugin/synth.h"
#include "plugin/ui/knob_tray.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/param_edit.h"
#include "plugin/ui/header_bar.h"
#include "plugin/ui/rail.h"
#include "plugin/ui/stage_rail.h"
#include "plugin/ui/wave_display.h"

#include <complex>

namespace {

using feathers::OscType;

/// Which engines the scope may be drawn for, said here apart from the code that decides it; the render case below holds the list to the sound.
constexpr std::pair<OscType, bool> kScopeShown[] = { { OscType::Morph, true },        { OscType::Stair, true },     { OscType::V5, true },
	                                                 { OscType::Resonate, true },     { OscType::BasicShapes, true }, { OscType::Additive, false },
	                                                 { OscType::Pluck, false },       { OscType::Fm, false },       { OscType::Sampler, false } };
static_assert(std::size(kScopeShown) == static_cast<size_t>(OscType::kCount));

template <class T>
T* firstOf(visage::Frame* frame) {
	for (visage::Frame* child : frame->children()) {
		if (T* hit = dynamic_cast<T*>(child)) {
			return hit;
		}
		if (T* below = firstOf<T>(child)) {
			return below;
		}
	}
	return nullptr;
}

struct FooterRig {
	QuietGuiHost host;
	ParamBridge bridge;
	Gui gui { host, bridge };
	feathers::ui::WaveDisplay* wave = nullptr;
	feathers::ui::KnobTray* tray = nullptr;
	feathers::ui::NotifyTray* notify = nullptr;

	explicit FooterRig(OscType atOpen = OscType::V5) {
		bridge.refresh();
		pick(atOpen);
		REQUIRE(Gui::isAvailable());
		REQUIRE(gui.create(CLAP_WINDOW_API_X11, false));
		REQUIRE(gui.setSize(Gui::kLogicalWidth, Gui::kLogicalHeight));
		wave = firstOf<feathers::ui::WaveDisplay>(gui.root());
		tray = firstOf<feathers::ui::KnobTray>(gui.root());
		// The readout is the editor's own child; the preset toast is the same class, added after it.
		for (visage::Frame* child : gui.root()->children()) {
			for (visage::Frame* inner : child->children()) {
				if (notify == nullptr) {
					notify = dynamic_cast<feathers::ui::NotifyTray*>(inner);
				}
			}
			if (notify == nullptr) {
				notify = dynamic_cast<feathers::ui::NotifyTray*>(child);
			}
		}
		REQUIRE(wave != nullptr);
		REQUIRE(tray != nullptr);
		REQUIRE(notify != nullptr);
		REQUIRE(notify != gui.presetToastForTest());
	}
	void pick(OscType engine) {
		(void)writeParamAsEdit(bridge, static_cast<clap_id>(ParamId::OscType), static_cast<double>(engine), "Engine");
	}
	void page(feathers::ui::StageMode::Surface surface) {
		auto* header = firstOf<feathers::ui::HeaderBar>(gui.root());
		REQUIRE(header != nullptr);
		header->showSurfaceForTest(surface);
		(void)gui.tickForTest();
	}
	/// `shown`: the scope. `fullRow`: the knob row has all its controls.
	void check(bool shown, bool fullRow = true) {
		CHECK(wave->isVisible() == shown);
		const float left = shown ? feathers::ui::KnobTray::kPadX + feathers::ui::WaveDisplay::kWidth : 0.0f;
		CHECK(tray->x() == doctest::Approx(left));
		// The readout stands in the footer's lower left where that is free (under the scope, or where the knobs are gone), and past the canvas's name where it is not.
		const float foot = tray->y() + tray->height();
		if (shown || !fullRow) {
			CHECK(notify->x() == doctest::Approx(feathers::ui::NotifyTray::kInsetX));
			CHECK(notify->y() + notify->height() == doctest::Approx(foot - feathers::ui::NotifyTray::kInsetY));
		}
		else {
			CHECK(notify->x() == doctest::Approx(150.0f));
			CHECK(notify->y() >= foot);
			CHECK(notify->y() + notify->height() <= foot + feathers::ui::Rail::kCollapsedWidth);
		}
	}
};

} // namespace

TEST_CASE("footer: the wave scope is shown under the engines it draws and gone under the rest, and a switch of engine re-decides") {
	FooterRig rig;
	const float right = rig.tray->x() + rig.tray->width();
	rig.check(true);
	rig.pick(OscType::Fm);
	(void)rig.gui.tickForTest();
	rig.check(false);
	CHECK(rig.tray->x() + rig.tray->width() == doctest::Approx(right)); // the row grew into the room, its far end where it was
	rig.pick(OscType::V5);
	(void)rig.gui.tickForTest();
	rig.check(true);
	for (const auto& [engine, shown] : kScopeShown) {
		CAPTURE(static_cast<int>(engine));
		rig.pick(engine);
		(void)rig.gui.tickForTest();
		rig.check(shown);
	}
}

TEST_CASE("footer: an editor opened on an engine the scope cannot draw opens without it") {
	for (const OscType engine : { OscType::Fm, OscType::Additive, OscType::Pluck }) {
		CAPTURE(static_cast<int>(engine));
		FooterRig rig { engine };
		rig.check(false);
	}
}

TEST_CASE("footer: at the default patch the engines the scope is shown for play the cycle it draws, and the hidden ones do not") {
	constexpr double rate = 48000.0;
	constexpr int key = 48; // C3, the pitch the picture is drawn at
	constexpr int harmonics = 40;
	const double f0 = 440.0 * std::pow(2.0, (key - 69) / 12.0);
	for (const auto& [engine, shown] : kScopeShown) {
		if (engine == OscType::Fm || engine == OscType::Sampler) {
			continue; // the FM voice sounds through the FM Rack and the Sampler's through the root Sampler, and the scope has no branch for either
		}
		CAPTURE(static_cast<int>(engine));
		feathers::ParamSet params;
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(engine));
		ParamBridge bridge;
		feathers::ui::WidgetRegistry registry;
		feathers::ui::WaveDisplay wave { bridge, registry };
		wave.setBounds(0.0f, 0.0f, feathers::ui::WaveDisplay::kWidth, feathers::ui::WaveDisplay::kHeight);
		bridge.publish(params);
		bridge.refresh();
		wave.refresh();
		const std::span<const float> curve = wave.curve();
		REQUIRE(curve.size() > 1);

		auto synth = std::make_unique<feathers::Synth>(params);
		synth->activate(rate, 4096);
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0); // a bare Synth has no bridge to route the strip envelope
		synth->noteOn(0, key, 1, 1.0);
		const size_t from = static_cast<size_t>(0.25 * rate), length = static_cast<size_t>(0.25 * rate);
		std::vector<float> out, left(256), right(256);
		while (out.size() < from + length) {
			synth->render(left.data(), right.data(), 256);
			for (size_t i = 0; i < left.size(); ++i) {
				out.push_back(0.5f * (left[i] + right[i]));
			}
		}

		// THE HARMONICS OF BOTH, then the best correlation over every start of the drawn cycle: 1 is the same waveform at any level.
		std::complex<double> played[harmonics + 1] {}, drawn[harmonics + 1] {};
		const size_t cycle = curve.size() - 1;
		for (int h = 1; h <= harmonics; ++h) {
			for (size_t i = 0; i < cycle; ++i) {
				drawn[h] += static_cast<double>(curve[i]) * std::polar(1.0, -2.0 * std::numbers::pi * h * static_cast<double>(i) / static_cast<double>(cycle));
			}
			for (size_t i = 0; i < length; ++i) {
				const double window = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(length));
				played[h] += window * out[from + i] * std::polar(1.0, -2.0 * std::numbers::pi * h * f0 * static_cast<double>(i) / rate);
			}
		}
		double pp = 0.0, dd = 0.0;
		for (int h = 1; h <= harmonics; ++h) {
			pp += std::norm(played[h]);
			dd += std::norm(drawn[h]);
		}
		REQUIRE(pp > 0.0);
		REQUIRE(dd > 0.0);
		double best = -1.0;
		for (int start = 0; start < 4096; ++start) {
			double dot = 0.0;
			for (int h = 1; h <= harmonics; ++h) {
				dot += std::real(played[h] * std::conj(drawn[h]) * std::polar(1.0, 2.0 * std::numbers::pi * h * start / 4096.0));
			}
			best = std::max(best, dot / std::sqrt(pp * dd));
		}
		CAPTURE(best);
		if (shown) {
			CHECK(best > 0.98);
		}
		else {
			CHECK(best < 0.8);
		}
	}
}

// ---- THE DEFAULT PATCH ------------------------------------------------------------------------------------------------------------------------------

#include "fx/fmsource/fm_source_slot.h"

TEST_CASE("fm default: every lane holds one Oscillator, a sine, A at full level and B to D at Level 0, and the kernel renders A alone") {
	ParamBridge bridge;
	Head head(bridge, false);
	fmx::Controls controls;
	for (size_t lane = 0; lane < fr::kLaneCount; ++lane) {
		CAPTURE(lane);
		REQUIRE(head.lane(lane)->chainLength() == 1);
		const DeviceInstanceId source = head.source(lane);
		REQUIRE(source != kNoInstance);
		fs::Row row {};
		for (size_t f = 0; f < row.size(); ++f) {
			row[f] = head.lane(lane)->fieldAt(source, f);
		}
		const auto at = [&](fs::Param p) { return row[static_cast<size_t>(p)]; };
		CHECK(at(fs::Param::Enabled) == 1.0f);
		CHECK(at(fs::Param::Kind) == 0.0f); // Basic Shapes
		CHECK(at(fs::Param::Sine) == 1.0f);
		CHECK(at(fs::Param::Triangle) == 0.0f);
		CHECK(at(fs::Param::Saw) == 0.0f);
		CHECK(at(fs::Param::Square) == 0.0f);
		CHECK(at(fs::Param::Level) == (lane == 0 ? 1.0f : 0.0f));
		for (size_t w = 0; w < fs::kWarpSlots; ++w) {
			CHECK(row[static_cast<size_t>(fs::Param::Warp1Type) + 4 * w] == 0.0f); // nothing routed
		}
		controls.slot[lane] = fs::slotControlsOf(fs::stateOf(row, row.size()));
	}
	// WHAT THAT COSTS: a slot out of the mix that reaches nothing is not rendered, so a default note pays for one oscillator.
	const auto rendered = [](const fmx::Controls& c) {
		auto voice = std::make_unique<fmx::Voice>();
		voice->setSampleRate(48000.0);
		voice->setControls(c);
		voice->noteOn(220.0, 1u);
		std::array<float, 64> out {};
		voice->renderMono(out.data(), static_cast<int>(out.size()));
		return std::array<bool, 4> { voice->renderedForTest(0), voice->renderedForTest(1), voice->renderedForTest(2), voice->renderedForTest(3) };
	};
	CHECK(rendered(controls) == std::array<bool, 4> { true, false, false, false });
	// NOT VACUOUS: B turned up is rendered.
	fmx::Controls up = controls;
	up.slot[1].level = 0.5f;
	CHECK(rendered(up) == std::array<bool, 4> { true, true, false, false });
}

// ---- ADDING TO AN FM LANE ---------------------------------------------------------------------------------------------------------------------------

#include "fx/eq/eq_types.h"
#include "fx/filter/filter_types.h"
#include "fx/harm/harm_types.h"
#include "plugin/ui/device_menu.h"

namespace {

/// The rows filed under `heading` in a column's add menu; absent heading, no rows.
std::vector<std::string> underHeading(feathers::ui::ChainColumn& column, const std::string& heading) {
	visage::PopupMenu menu = column.addMenuForTest();
	std::vector<std::string> rows;
	for (const visage::PopupMenu& entry : menu.options()) {
		if (entry.name().toUtf8() == heading) {
			for (const visage::PopupMenu& row : entry.options()) {
				rows.push_back(row.name().toUtf8());
			}
		}
	}
	return rows;
}

float polyOf(feathers::rack::RackBridge* lane, DeviceInstanceId id) { return lane->fieldAt(id, static_cast<size_t>(feathers::fx::harm::kTraits.perVoiceControl)); }

} // namespace

TEST_CASE("fm add menu: a lane with room for an oscillator leads with FM Oscillators, holding the Oscillator (the Wavetable is one of its kinds, not a device to add), which is not listed again below; Harm stays under Oscillators") {
	FmFixture f;
	f.stage.selectSlotForTest(1);
	f.stage.update();
	feathers::ui::ChainColumn* column = f.stage.columnForTest(1);
	REQUIRE(column != nullptr);
	const std::string oscillator = fs::kTraits.name, harm = feathers::fx::harm::kTraits.name;
	const auto holds = [](const std::vector<std::string>& rows, const std::string& name) { return std::count(rows.begin(), rows.end(), name); };
	// THE LANE HOLDS ITS OSCILLATOR: none is offered, so there is no such heading.
	CHECK(underHeading(*column, "FM Oscillators").empty());
	f.head.lane(1)->removeDevice(f.head.source(1));
	f.head.lane(1)->drain();
	f.stage.update();
	column = f.stage.columnForTest(1); // the lane's oscillator gone, the stage is rebuilt and its chains with it
	REQUIRE(column != nullptr);
	visage::PopupMenu menu = column->addMenuForTest();
	REQUIRE(!menu.options().empty());
	CHECK(menu.options().front().name().toUtf8() == "FM Oscillators");
	// THE WAVETABLE IS A KIND OF THE OSCILLATOR: the menu offers no device of that name.
	CHECK(underHeading(*column, "FM Oscillators") == std::vector<std::string> { oscillator });
	CHECK(holds(underHeading(*column, "Oscillators"), oscillator) == 0);
	CHECK(holds(underHeading(*column, "Oscillators"), "Wavetable") == 0);
	CHECK(holds(underHeading(*column, "Oscillators"), harm) == 1);
	// WITH THE LANE'S OSCILLATOR IN, none is offered or taken.
	REQUIRE(column->addDevice(fs::kTraits.tag) != kNoInstance);
	f.head.lane(1)->drain();
	f.stage.update();
	column = f.stage.columnForTest(1);
	REQUIRE(column != nullptr);
	CHECK(underHeading(*column, "FM Oscillators").empty());
	CHECK(column->addDevice(fs::kTraits.tag) == kNoInstance);
}

TEST_CASE("fm add: Harm added to a lane arrives with Poly on; an EQ arrives as it always does, and Harm added outside an FM lane arrives with Poly off") {
	namespace harm = feathers::fx::harm;
	namespace eq = feathers::fx::eq;
	REQUIRE(harm::kTraits.perVoiceControl >= 0);
	FmFixture f;
	f.stage.selectSlotForTest(1);
	f.stage.update();
	feathers::ui::ChainColumn* column = f.stage.columnForTest(1);
	REQUIRE(column != nullptr);
	feathers::rack::RackBridge* b = f.head.lane(1);
	const DeviceInstanceId made = column->addDevice(harm::kTraits.tag);
	REQUIRE(made != kNoInstance);
	b->drain();
	CHECK(polyOf(b, made) == 1.0f);

	// AN EFFECT IS LEFT AS IT COMES: every field of a lane's new EQ is the field of one added with no FM lane in sight.
	const DeviceInstanceId inLane = column->addDevice(eq::kTraits.tag);
	REQUIRE(inLane != kNoInstance);
	b->drain();
	const DeviceInstanceId plain = f.head.lane(2)->addDevice(eq::kTraits.tag);
	REQUIRE(plain != kNoInstance);
	f.head.lane(2)->drain();
	const device::Descriptor* described = b->descriptorFor(eq::kTraits.tag);
	REQUIRE(described != nullptr);
	for (size_t i = 0; i < described->params.size(); ++i) {
		CAPTURE(i);
		CHECK(b->fieldAt(inLane, i) == f.head.lane(2)->fieldAt(plain, i));
	}

	// AN EFFECT THAT HAS A POLY SWITCH keeps it off: only a sound-maker is switched on the way in.
	namespace filter = feathers::fx::filter;
	REQUIRE(filter::kTraits.perVoiceControl >= 0);
	const DeviceInstanceId filtered = column->addDevice(filter::kTraits.tag);
	REQUIRE(filtered != kNoInstance);
	b->drain();
	CHECK(b->fieldAt(filtered, static_cast<size_t>(filter::kTraits.perVoiceControl)) == 0.0f);

	// THE SAME COLUMN CLASS OVER A CHAIN THAT IS NOT AN FM LANE.
	feathers::ui::ChainColumn other(*f.head.lane(3), f.registry, f.mod, f.history, &f.tray);
	const DeviceInstanceId outside = other.addDevice(harm::kTraits.tag);
	REQUIRE(outside != kNoInstance);
	f.head.lane(3)->drain();
	CHECK(polyOf(f.head.lane(3), outside) == 0.0f);
}

TEST_CASE("footer: on FM's page Path, Pos X, Pos Y and the two that stay are drawn, where they were; the Sampler's page keeps only the two, Perform and every other engine keep the whole row, and a switch re-decides") {
	using Surface = feathers::ui::StageMode::Surface;
	FooterRig rig;
	// THE ROW IN ITS ORDER: Path, Pos X, Pos Y, Relief, Gamma, Weather, Width, then the two that stay.
	const auto cells = rig.tray->children();
	REQUIRE(cells.size() == 9);
	for (const auto& [at, name] : { std::pair<size_t, const char*> { 7, "Voice Level" }, std::pair<size_t, const char*> { 8, "Level" } }) {
		auto* knob = dynamic_cast<feathers::ui::Knob*>(cells[at]);
		REQUIRE(knob != nullptr);
		CHECK(std::string(knob->label()) == name);
	}
	const auto drawn = [&] {
		std::vector<bool> out;
		for (const visage::Frame* cell : cells) {
			out.push_back(cell->isVisible());
		}
		return out;
	};
	const std::vector<bool> whole(9, true);
	const std::vector<bool> cut { false, false, false, false, false, false, false, true, true };
	// FM'S PAGE KEEPS THE PUCK'S THREE (Path, Pos X, Pos Y) beside the two that stay: they drive the real parameters there, so they are on the page.
	const std::vector<bool> fmCut { true, true, true, false, false, false, false, true, true };
	rig.page(Surface::Explore);
	CHECK(drawn() == whole);
	rig.page(Surface::Perform);
	rig.pick(OscType::Fm);
	(void)rig.gui.tickForTest();
	CHECK(drawn() == whole);
	const float voiceX = cells[7]->x(), levelX = cells[8]->x(); // FM's whole row, as Perform has it
	rig.page(Surface::Explore);
	CHECK(drawn() == fmCut);
	CHECK(cells[7]->x() == voiceX);
	CHECK(cells[8]->x() == levelX);
	rig.check(false, true); // knobs stand at the row's left, so the readout takes the canvas head strip
	rig.page(Surface::Perform);
	CHECK(drawn() == whole);
	rig.check(false, true);
	rig.page(Surface::Explore);
	CHECK(drawn() == fmCut);
	rig.check(false, true);
	for (const auto& [engine, scope] : kScopeShown) {
		CAPTURE(static_cast<int>(engine));
		rig.pick(engine);
		(void)rig.gui.tickForTest();
		// THE SAMPLER'S PAGE IS CUT AS FM'S IS: a root device makes its sound, and the terrain's character builds nothing for it.
		const bool rootEngine = engine == OscType::Fm || engine == OscType::Sampler;
		CHECK(drawn() == (engine == OscType::Fm ? fmCut : rootEngine ? cut : whole)); // hidden, not greyed, wherever the engine is not FM
		rig.check(scope, engine == OscType::Fm || !rootEngine);
	}
	// WITH THE STAGE CLOSED the page is still Explore's and no stage frame moves with the engine; from Additive the scope does not move either. The row has to notice for itself.
	rig.pick(OscType::Additive);
	(void)rig.gui.tickForTest();
	rig.gui.stageRailForTest()->setCollapsed(true);
	(void)rig.gui.tickForTest();
	CHECK(drawn() == whole);
	rig.pick(OscType::Fm);
	(void)rig.gui.tickForTest();
	CHECK(drawn() == fmCut);
}

TEST_CASE("footer: on FM's page Path, Pos X and Pos Y each move their parameter when driven, and they are gone (not greyed) under the Sampler's page") {
	using Surface = feathers::ui::StageMode::Surface;
	FooterRig rig;
	rig.pick(OscType::Fm);
	(void)rig.gui.tickForTest();
	rig.page(Surface::Explore);
	const auto cells = rig.tray->children();
	REQUIRE(cells.size() == 9);
	struct Row {
		size_t cell;
		ParamId id;
		const char* label;
	};
	const Row rows[] = { { 0, ParamId::Path, "Path" }, { 1, ParamId::PosX, "Pos X" }, { 2, ParamId::PosY, "Pos Y" } };
	for (const Row& row : rows) {
		CAPTURE(row.label);
		auto* knob = dynamic_cast<feathers::ui::Knob*>(cells[row.cell]);
		REQUIRE(knob != nullptr);
		CHECK(std::string(knob->label()) == row.label);
		REQUIRE(cells[row.cell]->isVisible());
		CHECK(knob->enabled()); // live, not greyed
		const double before = rig.bridge.value(static_cast<clap_id>(row.id));
		const visage::Bounds b = knob->bounds();
		const float cx = b.width() * 0.5f;
		const float cy = feathers::ui::Knob::kDiameter * 0.5f;
		// DRIVEN AS A HAND DRIVES IT, a drag a fifth of the travel: the parameter moves (by value, restated from the travel and the range).
		knob->processMouseDown(at(cx, cy));
		knob->processMouseDrag(at(cx, cy - feathers::ui::Knob::kDragRange * 0.2f));
		knob->processMouseUp(at(cx, cy - feathers::ui::Knob::kDragRange * 0.2f));
		(void)rig.gui.tickForTest();
		const ParamDesc* desc = feathers::findParam(static_cast<clap_id>(row.id));
		REQUIRE(desc != nullptr);
		const double want = std::clamp(before + 0.2 * (desc->max - desc->min), desc->min, desc->max);
		CHECK(rig.bridge.value(static_cast<clap_id>(row.id)) == doctest::Approx(want).epsilon(1e-3));
		CHECK(rig.bridge.value(static_cast<clap_id>(row.id)) != doctest::Approx(before).epsilon(1e-9));
	}
	// HIDDEN, NOT GREYED, WHEREVER THE ENGINE IS NOT FM: the Sampler's page takes the three off.
	rig.pick(OscType::Sampler);
	(void)rig.gui.tickForTest();
	for (size_t i = 0; i < 3; ++i) {
		CHECK_FALSE(cells[i]->isVisible());
	}
}

// ---- WHICH LANES CAN BE A SOURCE ---------------------------------------------------------------------------------------------------------------------

#include "fx/drum/drum_types.h"
#include "plugin/ui/tooltip.h"

namespace {

/// A STAGE OVER A HOLDER THAT RUNS: the engine's verdict on a lane is of its last block.
struct SendRig {
	FmFixture f;
	SendRig() {
		fr::kContainerOps.setVoices(f.head.storage, 4);
		fr::kAudioOps.prepare(f.head.storage, 48000.0, 256);
		f.head.setSource(0, fs::Param::Warp1Type, 1.0); // PM
		f.head.setSource(0, static_cast<fs::Param>(static_cast<size_t>(fs::Param::Warp1Type) + 2), static_cast<double>(fs::kWarpSourceLaneA + 1)); // from B
		f.head.lane(0)->drain();
	}
	void block() {
		for (size_t i = 0; i < fr::kLaneCount; ++i) {
			f.head.lane(i)->drain();
		}
		fr::kAudioOps.beginPerVoiceBlock(f.head.storage);
		f.stage.update();
	}
	/// Add to lane B by the lane's own (+).
	DeviceInstanceId addToB(const char* tag) {
		f.stage.selectSlotForTest(1);
		f.stage.update();
		feathers::ui::ChainColumn* column = f.stage.columnForTest(1);
		REQUIRE(column != nullptr);
		const DeviceInstanceId id = column->addDevice(tag);
		REQUIRE(id != kNoInstance);
		return id;
	}
	/// A's first warp as the card shows it now: whether its Amount takes a hand, and what hovering it says.
	std::pair<bool, std::string> amount() {
		block();
		feathers::ui::FmSourceCard* card = f.card(0);
		const feathers::ui::Knob* knob = card->warpAmountForTest(0);
		CHECK(knob->enabled() == card->warpAmountLiveForTest(0));
		std::string text = feathers::ui::hoverText(*knob, { knob->faceDiameter() * 0.5f, static_cast<float>(knob->height()) * 0.5f });
		const size_t dash = text.find("\xe2\x80\x94 "); // the cell's Amount names itself before what it says: "Oscillator Warp 1 Amount — ..."
		if (dash != std::string::npos) {
			text.erase(0, dash + 4);
		}
		return { knob->enabled(), text };
	}
};

bool says(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }

} // namespace

TEST_CASE("fm send: effects after what makes lane B's sound leave A's Amount live, saying the modulation is taken from it before them; an Oscillator switched off says to turn it on; an effect alone makes no sound to send") {
	namespace eq = feathers::fx::eq;
	namespace filter = feathers::fx::filter;
	namespace harm = feathers::fx::harm;
	SendRig rig;
	const std::string fromOscillator = "Modulation is taken from " + std::string(fs::kTraits.name) + ", before the lane's effects.";
	// B'S OSCILLATOR ALONE: heard, and nothing to add to the Amount's own words.
	auto [live, text] = rig.amount();
	CHECK(live);
	CHECK(!says(text, "lane B"));
	CHECK(!says(text, "Modulation is taken"));
	const DeviceInstanceId equaliser = rig.addToB(eq::kTraits.tag);
	std::tie(live, text) = rig.amount();
	CHECK(live);
	CHECK(says(text, fromOscillator.c_str()));
	// A FILTER WITH ITS POLY OFF, AND A HARM, are effects behind the Oscillator like any other: the same words.
	(void)rig.addToB(filter::kTraits.tag);
	const DeviceInstanceId bank = rig.addToB(harm::kTraits.tag);
	rig.f.head.lane(1)->setField(bank, static_cast<size_t>(harm::kTraits.perVoiceControl), 0.0f);
	std::tie(live, text) = rig.amount();
	CHECK(live);
	CHECK(says(text, fromOscillator.c_str()));
	CHECK(!says(text, "Poly"));
	CHECK(!says(text, "Level"));
	CHECK(!says(text, "later"));
	(void)equaliser;
	// SWITCHED OFF, the Oscillator has nothing to hand over, whatever follows it.
	rig.f.head.setSource(1, fs::Param::Enabled, 0.0);
	std::tie(live, text) = rig.amount();
	CHECK(!live);
	CHECK(text == "turn the Oscillator in lane B on to use it as a source");
	rig.f.head.lane(1)->removeDevice(rig.f.head.source(1));
	rig.f.head.lane(1)->removeDevice(bank);
	std::tie(live, text) = rig.amount();
	CHECK(!live);
	CHECK(text == "lane B has nothing that makes sound");
}

TEST_CASE("fm send: a generator in lane B is named as the sender; with its Poly off the Amount greys and says to turn it on, and one with no Poly switch is said not to send") {
	namespace drum = feathers::fx::drumdevice;
	namespace eq = feathers::fx::eq;
	namespace harm = feathers::fx::harm;
	SendRig rig;
	rig.f.head.lane(1)->removeDevice(rig.f.head.source(1));
	const DeviceInstanceId bank = rig.addToB(harm::kTraits.tag);
	auto [live, text] = rig.amount();
	CHECK(live);
	CHECK(!says(text, "Modulation is taken"));
	(void)rig.addToB(eq::kTraits.tag);
	std::tie(live, text) = rig.amount();
	CHECK(live);
	CHECK(says(text, ("Modulation is taken from " + std::string(harm::kTraits.name) + ", before the lane's effects.").c_str()));
	rig.f.head.lane(1)->setField(bank, static_cast<size_t>(harm::kTraits.perVoiceControl), 0.0f);
	std::tie(live, text) = rig.amount();
	CHECK(!live);
	CHECK(text == "turn Poly on for " + std::string(harm::kTraits.name) + " in lane B to use it as a source");
	rig.f.head.lane(1)->removeDevice(bank);
	REQUIRE(drum::kTraits.perVoiceControl < 0);
	(void)rig.addToB(drum::kTraits.tag);
	std::tie(live, text) = rig.amount();
	CHECK(!live);
	CHECK(text == std::string(drum::kTraits.name) + " in lane B cannot send: it does not run per note");
}

#include "plugin/ui/expanded_overlay.h"
#include "rack/chain_expanded.cpp"

// THE STAGE'S LANES ARE GONE WITH THE ENGINE THAT HELD THEM, AND THE STAGE MAY BE HIDDEN IN THE SAME BEAT: a card it built over a lane that no longer exists must not stay in the tree, because the editor's zoom (and any other
// walk of the tree, hidden frames included) reaches it, and the card asks its host (the lane's bridge, freed) whether it shows outputs. Seen in the released editor: a crash in FxCard::ownFrame, from the header's zoom
// button, on an FM source card, after the engine had moved off FM. The stage is only updated while it is shown, so it must drop what it was built over before it is hidden, or while it is.
TEST_CASE("fm stage: the engine leaves FM and the stage is hidden in the beat the rack's body goes: the zoom then reaches no card over a freed lane") {
	feathers::rack::registerChainExpandedView();
	QuietGuiHost host;
	ParamBridge bridge;
	bridge.refresh();
	(void)writeParamAsEdit(bridge, static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm), "Engine");
	std::optional<Head> head;
	head.emplace(bridge, false);
	Gui gui { host, bridge };
	REQUIRE(Gui::isAvailable());
	REQUIRE(gui.create(CLAP_WINDOW_API_X11, false));
	REQUIRE(gui.setSize(Gui::kLogicalWidth, Gui::kLogicalHeight));
	const auto beat = [&] {
		if (head.has_value()) {
			for (size_t i = 0; i < fr::kLaneCount; ++i) {
				head->lane(i)->drain();
			}
		}
		(void)gui.tickForTest();
	};
	auto* header = firstOf<feathers::ui::HeaderBar>(gui.root());
	REQUIRE(header != nullptr);
	header->showSurfaceForTest(feathers::ui::StageMode::Surface::Explore);
	beat();
	feathers::ui::FmStage* stage = gui.fmForTest();
	REQUIRE(stage != nullptr);
	REQUIRE(stage->seatedForTest());
	REQUIRE(stage->isVisible());
	stage->selectSlotForTest(0);
	beat();
	REQUIRE(stage->columnForTest(0) != nullptr); // the oscillator's card stands over lane A's host
	// THE ENGINE LEAVES FM and the body goes, in one beat: the stage is hidden by the same tick that would have told it
	(void)writeParamAsEdit(bridge, static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::V5), "Engine");
	bridge.fxBodies().detach(head->id);
	beat();
	CHECK_FALSE(stage->isVisible());
	CHECK_FALSE(stage->seatedForTest());
	CHECK(stage->columnForTest(0) == nullptr); // nothing is left standing over the freed lanes
	head.reset(); // the lanes are freed
	REQUIRE(header->onUiScaleStep != nullptr);
	header->onUiScaleStep(1); // the header's zoom button
	beat();
	header->onUiScaleStep(-1);
	beat();
}


TEST_CASE("fm window: an EQ's and a Harm's card in an FM lane carry the expand mark, a press on it opens that device's window and a second closes it, and each lane's windows are its own") {
	namespace eq = feathers::fx::eq;
	namespace harm = feathers::fx::harm;
	feathers::rack::registerChainExpandedView();
	// THE ENGINE'S BODY OUTLIVES THE EDITOR that reads it, so both are built here in that order.
	QuietGuiHost host;
	ParamBridge bridge;
	bridge.refresh();
	(void)writeParamAsEdit(bridge, static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm), "Engine");
	Head head(bridge, false);
	Gui gui { host, bridge };
	REQUIRE(Gui::isAvailable());
	REQUIRE(gui.create(CLAP_WINDOW_API_X11, false));
	REQUIRE(gui.setSize(Gui::kLogicalWidth, Gui::kLogicalHeight));
	const auto beat = [&] {
		for (size_t i = 0; i < fr::kLaneCount; ++i) {
			head.lane(i)->drain();
		}
		(void)gui.tickForTest();
	};
	auto* header = firstOf<feathers::ui::HeaderBar>(gui.root());
	REQUIRE(header != nullptr);
	header->showSurfaceForTest(feathers::ui::StageMode::Surface::Explore);
	beat();
	feathers::ui::FmStage* stage = gui.fmForTest();
	REQUIRE(stage != nullptr);
	REQUIRE(stage->seatedForTest());
	REQUIRE(stage->isVisible()); // the editor's tick updates a shown stage alone
	feathers::ui::ExpandedOverlay* overlay = gui.expandedForTest();
	REQUIRE(overlay != nullptr);

	const auto lane = [&](int slot) {
		stage->selectSlotForTest(slot);
		beat();
		feathers::ui::ChainColumn* column = stage->columnForTest(slot);
		REQUIRE(column != nullptr);
		return column;
	};
	// A PRESS WHERE THE MARK IS DRAWN, on the card the editor really shows there.
	const auto pressMark = [&](feathers::ui::ChainColumn* column, DeviceInstanceId id) {
		column->syncCards();
		feathers::ui::FxCard* card = column->cardOf(id);
		REQUIRE(card != nullptr);
		const visage::Bounds mark = card->expandBounds();
		REQUIRE(mark.width() > 0.0f);
		visage::MouseEvent e {};
		e.position = { mark.x() + mark.width() * 0.5f, mark.y() + mark.height() * 0.5f };
		e.button_id = visage::kMouseButtonLeft;
		e.button_state = visage::kMouseButtonLeft;
		e.repeat_click_count = 1;
		card->onMouseDown().callback(e);
		card->onMouseUp().callback(e);
		beat();
	};

	feathers::ui::ChainColumn* a = lane(0);
	const DeviceInstanceId equaliser = a->addDevice(eq::kTraits.tag);
	const DeviceInstanceId bank = a->addDevice(harm::kTraits.tag);
	REQUIRE(equaliser != kNoInstance);
	REQUIRE(bank != kNoInstance);
	beat();
	REQUIRE(overlay->panelCount() == 0);
	// AND NO PRE / POST CHIP on a lane's card, the Oscillator's and a card built with the column included.
	a->syncCards();
	for (feathers::ui::FxCard* card : a->cardsForTest()) {
		CHECK(card->siteBounds().width() == 0.0f);
	}
	for (const DeviceInstanceId id : { equaliser, bank }) {
		CAPTURE(id);
		pressMark(a, id);
		REQUIRE(overlay->panelCount() == 1);
		REQUIRE(overlay->contentForTest() != nullptr); // the device's own window, not the plain grid
		CHECK(overlay->contentForTest()->watchedDevice() == id);
		CHECK(overlay->contentForTest()->nest() == a->nest());
		CHECK_FALSE(a->nest().top());
		CHECK(a->nest().depth == 1);
		beat();
		CHECK(overlay->panelCount() == 1); // the editor's sweep of gone devices leaves a lane's window be
		pressMark(a, id);
		CHECK(overlay->panelCount() == 0);
	}

	// TWO LANES NUMBER THEIR DEVICES ALIKE: opening B's EQ leaves A's window up.
	pressMark(a, equaliser);
	feathers::ui::ChainColumn* b = lane(1);
	CHECK(b->nest() != a->nest());
	const DeviceInstanceId inB = b->addDevice(eq::kTraits.tag);
	REQUIRE(inB != kNoInstance);
	beat();
	pressMark(b, inB);
	CHECK(overlay->panelCount() == 2);

	// A DEVICE REMOVED TAKES ITS WINDOW, its lane's neighbour keeps its own; the rack's body going takes the rest.
	CHECK(stage->selectedSlotForTest() == 1);
	head.lane(0)->removeDevice(equaliser); // from the lane behind, by the chain's own road (an undo's)
	beat();
	CHECK(overlay->panelCount() == 1);
	CHECK(overlay->contentForTest()->watchedDevice() == inB);
	bridge.fxBodies().detach(head.id); // as leaving the engine does: the stage's lanes go, and what they opened with them
	REQUIRE(bridge.fxBodies().surfaceOf(head.id) == nullptr);
	beat();
	CHECK_FALSE(stage->seatedForTest());
	CHECK(overlay->panelCount() == 0);
}

TEST_CASE("fm warp: each phase warp maps the cycle as its definition says, amount 0 is the read left alone to the bit for all but Mirror, and no slope exceeds its stated bound") {
	namespace fw = feathers::fmwarp;
	using W = fw::PhaseWarp;
	const W all[] = { W::Bend, W::Asym, W::PulseWidth, W::SyncWindow, W::Mirror, W::Filter, W::Clip, W::Fold, W::Quantize, W::PhaseDist };
	const auto rational = [](double p, double g) { return p / (p + (1.0 - p) * g); };
	// RESTATED, from the definitions and not from the header: the phase read and the gain at amount a.
	const auto expected = [&](W w, double a, double p) -> std::pair<double, double> {
		const double ratio = 1.0 + 7.0 * a, in = std::min(1.0, 8.0 * a);
		switch (w) {
		case W::Bend: {
			const double x = 2.0 * p - 1.0;
			return { 0.5 + (x < 0.0 ? -0.5 : 0.5) * rational(std::abs(x), std::pow(2.0, 3.0 * a)), 1.0 };
		}
		case W::Asym: return { rational(p, std::pow(2.0, 3.0 * a)), 1.0 };
		case W::PulseWidth: return { std::min(1.0, p / (1.0 - 0.875 * a)), 1.0 };
		case W::SyncWindow: return { std::fmod(p * ratio, 1.0), 1.0 - in * (1.0 - std::min(1.0, 8.0 * (1.0 - p))) };
		case W::Filter: return { std::fmod(p * ratio, 1.0), 1.0 - in * p };
		case W::Mirror: {
			const double q = rational(p, std::pow(2.0, 3.0 * (a - 0.5)));
			return { q < 0.5 ? 2.0 * q : 2.0 - 2.0 * q, 1.0 };
		}
		case W::Clip: return { std::min(1.0, std::max(0.0, 0.5 + (p - 0.5) * (1.0 + 3.0 * a))), 1.0 };
		case W::Fold: {
			// a triangle wave of period 4 is the driven value folded between -1 and 1
			const double x = (2.0 * p - 1.0) * (1.0 + 3.0 * a);
			const double folded = 2.0 / kPi * std::asin(std::sin(kPi * 0.5 * x));
			return { 0.5 + 0.5 * folded, 1.0 };
		}
		case W::Quantize: {
			const double steps = std::pow(2.0, 11.0 - 9.0 * a);
			return { (p * steps - std::fmod(p * steps, 1.0)) / steps, 1.0 };
		}
		case W::PhaseDist: {
			const double knee = 0.5 - 0.45 * a;
			return { p < knee ? p * (0.5 / knee) : 1.0 - (1.0 - p) * (0.5 / (1.0 - knee)), 1.0 };
		}
		default: return { p, 1.0 };
		}
	};
	// two phases are the same read when they differ by whole cycles
	const auto apart = [](double a, double b) { return std::abs(a - b - std::round(a - b)); };
	for (const W w : all) {
		CAPTURE(static_cast<int>(w));
		for (const float amount : { 0.05f, 0.3f, 0.5f, 0.8f, 1.0f }) {
			CAPTURE(amount);
			const fw::Prepared prepared = fw::prepare(w, amount, 0.0f);
			const double bound = fw::speedUp(w, amount, 0.0f);
			double worst = 0.0, off = 0.0, steepest = 0.0, last = 0.0;
			constexpr int N = 20000;
			for (int i = 0; i < N; ++i) {
				const double p = static_cast<double>(i) / N;
				const fw::Warped got = fw::apply(prepared, p);
				REQUIRE((got.phase >= 0.0 && got.phase < 1.0));
				const auto [phase, gain] = expected(w, static_cast<double>(amount), p);
				worst = std::max(worst, apart(got.phase, phase));
				off = std::max(off, std::abs(static_cast<double>(got.gain) - gain));
				// a sync's restart is a jump of the read, not a slope
				const bool restarts = (w == W::SyncWindow || w == W::Filter) && got.phase < last;
				if (i > 0 && !restarts) {
					steepest = std::max(steepest, apart(got.phase, last) * N);
				}
				last = got.phase;
			}
			CHECK(worst < (w == W::Fold ? 1.0e-6 : 1.0e-9)); // Fold's restatement goes through asin, blunt at the turns
			CHECK(off < 1.0e-6);
			if (w == W::Quantize) {
				CHECK(bound == 1.0); // a staircase's jumps are no slope
			}
			else {
				CHECK(steepest <= bound * (1.0 + 1.0e-6));
				CHECK(steepest >= bound * 0.9); // and the bound is not idle
			}
		}
		if (w != W::Mirror) {
			const fw::Prepared none = fw::prepare(w, 0.0f, 0.0f);
			for (const double p : { 0.0, 0.1234567, 0.5, 0.875, 0.9999999 }) {
				const fw::Warped got = fw::apply(none, p);
				CHECK(got.phase == p);
				CHECK(got.gain == 1.0f);
			}
			CHECK(fw::speedUp(w, 0.0f, 0.0f) == 1.0);
		}
	}
	CHECK(fw::apply(fw::prepare(W::Mirror, 0.0f, 0.0f), 0.9).phase != 0.9);
	// THE TABLE NAMES THEM: every phase warp has one row, which needs no source and is no route.
	for (const W w : all) {
		int rows = 0;
		for (int t = 0; t < fs::kWarpTypeCount; ++t) {
			if (fs::kWarpTypes[t].phase == w) {
				++rows;
				CHECK(!fs::kWarpTypes[t].needsSource);
				CHECK(fs::phaseWarpOf({ t, 1.0f, fs::kWarpSourceNormal, 0.0f }) == w);
				CHECK(!fs::warpActive({ t, 1.0f, fs::kWarpSourceNormal, 0.0f }, 0));
			}
		}
		CHECK(rows == 1);
	}
}

TEST_CASE("fm warp: the card's wave picture is drawn through the lane's phase warps, slot 1 then slot 2") {
	FmFixture f;
	constexpr int kPoints = 400;
	const std::vector<float> plain = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	REQUIRE(std::string(fs::kWarpTypes[6].name) == "Pulse width");
	REQUIRE(std::string(fs::kWarpTypes[5].name) == "Asym");
	f.head.setSource(0, fs::Param::Warp1Type, 6.0);
	f.head.setSource(0, fs::Param::Warp1Amount, 0.5);
	f.head.setSource(0, static_cast<fs::Param>(static_cast<size_t>(fs::Param::Warp1Type) + 4), 5.0);
	f.head.setSource(0, static_cast<fs::Param>(static_cast<size_t>(fs::Param::Warp1Type) + 5), 0.5);
	f.head.lane(0)->drain();
	f.stage.update();
	const std::vector<float> warped = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	// THE DEFAULT SOURCE IS A SINE: the read is squeezed (slot 1), then bent (slot 2).
	for (const int i : { 7, 31, 63, 99, 150, 260 }) {
		CAPTURE(i);
		const double p = std::fmod(2.0 * i / kPoints, 1.0);
		const double squeezed = std::min(1.0, p / (1.0 - 0.875 * 0.5));
		const double q = squeezed < 1.0 ? squeezed : 0.0;
		const double bent = q / (q + (1.0 - q) * std::pow(2.0, 1.5));
		CHECK(std::abs(warped[static_cast<size_t>(i)] - std::sin(2.0 * kPi * bent)) < 0.01);
	}
	CHECK(warped != plain);
}

TEST_CASE("fm send: a Wavetable-kind Oscillator in lane B is that lane's oscillator: A's Amount is live, effects after it are named as behind it, and switched off it says to turn it on") {
	namespace eq = feathers::fx::eq;
	SendRig rig;
	rig.f.kind(1, 4); // Wavetable
	rig.block();
	const DeviceInstanceId table = rig.f.head.source(1);
	auto [live, text] = rig.amount();
	CHECK(live);
	(void)rig.addToB(eq::kTraits.tag);
	std::tie(live, text) = rig.amount();
	CHECK(live);
	CHECK(says(text, ("Modulation is taken from " + std::string(feathers::fx::fmsource::kTraits.name) + ", before the lane's effects.").c_str()));
	rig.f.head.lane(1)->setField(table, static_cast<size_t>(feathers::fx::fmsource::kTraits.enableControl), 0.0f);
	std::tie(live, text) = rig.amount();
	CHECK(!live);
	CHECK(text == "turn the " + std::string(feathers::fx::fmsource::kTraits.name) + " in lane B on to use it as a source");
}

#include "dsp/wavetable_builtin.h"

namespace {

/// A lane A whose Oscillator is set to the Wavetable kind, with its card.
struct TableRig {
	FmFixture f;
	DeviceInstanceId id = kNoInstance;
	TableRig() {
		f.kind(0, 4); // Wavetable
		id = f.head.source(0);
		REQUIRE(id != kNoInstance);
		f.head.lane(0)->drain();
		f.stage.update();
		f.stage.selectSlotForTest(0);
		f.stage.update();
	}
	void set(feathers::fx::fmsource::Param p, double v) {
		f.head.lane(0)->setField(id, static_cast<size_t>(p), static_cast<float>(v));
		f.head.lane(0)->drain();
		f.stage.update();
	}
	[[nodiscard]] float field(feathers::fx::fmsource::Param p) const { return f.head.lane(0)->fieldAt(id, static_cast<size_t>(p)); }
	feathers::ui::FmSourceCard* card() {
		auto* c = dynamic_cast<feathers::ui::FmSourceCard*>(f.stage.columnForTest(0)->cardOf(id));
		REQUIRE(c != nullptr);
		(void)c->updateContent();
		return c;
	}
};

} // namespace

TEST_CASE("wavetable kind: in a lane the Oscillator's card has the table's box beside Kind, the surface, Level, Position, the pitch boxes and two warp slots, a frame for each, none over another, and the wave's own controls hidden") {
	namespace wt = feathers::fx::fmsource;
	TableRig rig;
	feathers::ui::FmSourceCard* card = rig.card();
	REQUIRE(card->tablePictureForTest() != nullptr);
	CHECK(card->tablePictureForTest()->isVisible());
	CHECK(!card->pictureForTest()->isVisible());
	CHECK(card->descriptor() == &wt::kDescriptor);
	CHECK(card->laneForTest() == 0);
	// REMOVE FUNDAMENTAL IS A CHIP, and reads the field both ways (default off).
	REQUIRE(rig.card()->removeFundChipForTest() != nullptr);
	CHECK(!rig.card()->removeFundChipForTest()->on());
	rig.set(wt::Param::RemoveFund, 1.0);
	CHECK(rig.card()->removeFundChipForTest()->on());
	rig.set(wt::Param::RemoveFund, 0.0);
	CHECK(!rig.card()->removeFundChipForTest()->on());
	// FRAME NORMALIZE IS A CHIP TOO: on by default, reading its field both ways.
	REQUIRE(rig.card()->normalizeChipForTest() != nullptr);
	CHECK(rig.card()->normalizeChipForTest()->on());
	rig.set(wt::Param::FrameNorm, 0.0);
	CHECK(!rig.card()->normalizeChipForTest()->on());
	rig.set(wt::Param::FrameNorm, 1.0);
	CHECK(rig.card()->normalizeChipForTest()->on());
	card = rig.card();
	std::set<visage::Frame*> frames { card->tablePictureForTest(), card->removeFundChipForTest(), card->normalizeChipForTest() };
	const std::set<wt::Param> shown { wt::Param::Table, wt::Param::Position, wt::Param::RemoveFund, wt::Param::FrameNorm, wt::Param::Poly, wt::Param::Level, wt::Param::PitchOct, wt::Param::PitchSemi, wt::Param::Coarse, wt::Param::Fine,
		wt::Param::RatioNum, wt::Param::RatioDen, wt::Param::StackCount, wt::Param::StackDetune, wt::Param::StackSpread, wt::Param::Warp1Type, wt::Param::Warp1Amount, wt::Param::Warp1Var, wt::Param::Warp1In, wt::Param::Warp2Type,
		wt::Param::Warp2Amount, wt::Param::Warp2Var, wt::Param::Warp2In };
	for (size_t i = 0; i < wt::kDescriptor.params.size(); ++i) {
		const auto p = static_cast<wt::Param>(i);
		CAPTURE(wt::kDescriptor.params[i].key);
		visage::Frame* frame = card->frameOfForTest(i);
		CHECK((frame != nullptr && frame->isVisible()) == (shown.count(p) == 1));
		if (frame != nullptr && frame->isVisible()) {
			frames.insert(frame);
		}
	}
	for (visage::Frame* a : frames) {
		CHECK(a->x() >= 0.0f);
		CHECK(a->y() >= 0.0f);
		CHECK(a->x() + a->width() <= card->width() + 0.5f);
		CHECK(a->y() + a->height() <= card->height() + 0.5f);
		CHECK(a->width() > 10.0f);
		for (visage::Frame* b : frames) {
			if (a < b) {
				const bool apart = a->x() + a->width() <= b->x() + 0.5f || b->x() + b->width() <= a->x() + 0.5f || a->y() + a->height() <= b->y() + 0.5f || b->y() + b->height() <= a->y() + 0.5f;
				CHECK(apart);
			}
		}
	}
	// A PHASE WARP AND A ROUTE GREY AS THE OSCILLATOR'S DO.
	rig.set(wt::Param::Warp1Type, 4.0); // Bend
	CHECK(rig.card()->warpAmountLiveForTest(0));
	rig.set(wt::Param::Warp1Type, 1.0); // PM from B, which has its Oscillator
	CHECK(rig.card()->warpAmountLiveForTest(0));
}

TEST_CASE("wavetable card: the picture is the table's two neighbouring frames at Position, crossfaded, and a drag across it sets Position") {
	namespace wt = feathers::fx::fmsource;
	namespace tables = feathers::wavetable;
	TableRig rig;
	rig.set(wt::Param::FrameNorm, 0.0); // these sections are compared with the raw frames; the Normalize check is its own
	rig.set(wt::Param::Table, 1.0); // Harmonic Build-up: its first frames hold a few partials, which any mip of the picture keeps whole
	rig.set(wt::Param::Position, 3.25 / 63.0);
	const std::vector<float> source = tables::builtinSource(1);
	const double position = rig.field(wt::Param::Position);
	const double at = position * 63.0;
	const int first = static_cast<int>(at);
	REQUIRE(first == 3);
	constexpr int kPoints = 256;
	const std::vector<float> drawn = rig.card()->tablePictureForTest()->samplesForTest(kPoints);
	REQUIRE(drawn.size() == static_cast<size_t>(kPoints));
	double worst = 0.0, plain = 0.0;
	for (int i = 0; i < kPoints; ++i) {
		const size_t x = static_cast<size_t>((2 * i * 2048 / kPoints) % 2048);
		const double a = source[static_cast<size_t>(first) * 2048 + x], b = source[static_cast<size_t>(first + 1) * 2048 + x];
		worst = std::max(worst, std::abs(drawn[static_cast<size_t>(i)] - (a + (b - a) * (at - first))));
		plain = std::max(plain, std::abs(drawn[static_cast<size_t>(i)] - a));
	}
	CHECK(worst < 1.0e-3);
	CHECK(plain > 1.0e-2); // and it is not just the first frame

	feathers::ui::FmTablePicture* picture = rig.card()->tablePictureForTest();
	const float w = picture->width(), margin = feathers::ui::FmTablePicture::kMargin;
	const auto press = [&](float x) {
		visage::MouseEvent e {};
		e.position = { x, 10.0f };
		e.button_id = visage::kMouseButtonLeft;
		e.button_state = visage::kMouseButtonLeft;
		picture->processMouseDown(e);
		picture->processMouseUp(e);
		rig.f.head.lane(0)->drain();
	};
	press(margin + (w - 2.0f * margin) * 0.75f);
	CHECK(rig.field(wt::Param::Position) == doctest::Approx(0.75f).epsilon(0.001));
	CHECK(picture->markX() == doctest::Approx(margin + (w - 2.0f * margin) * 0.75f).epsilon(0.001));
	press(-20.0f);
	CHECK(rig.field(wt::Param::Position) == 0.0f);
	press(w + 20.0f);
	CHECK(rig.field(wt::Param::Position) == 1.0f);
	// THROUGH A PHASE WARP: Pulse width at half reads the cycle in 56% of the period and holds the start for the rest.
	rig.set(wt::Param::Position, 3.25 / 63.0);
	rig.set(wt::Param::Warp1Type, 6.0);
	rig.set(wt::Param::Warp1Amount, 0.5);
	REQUIRE(std::string(feathers::fx::fmsource::kWarpTypes[6].name) == "Pulse width");
	const std::vector<float> squeezed = rig.card()->tablePictureForTest()->samplesForTest(kPoints);
	CHECK(squeezed[kPoints * 3 / 8] == doctest::Approx(drawn[0]));
	CHECK(squeezed[static_cast<size_t>(kPoints * 9 / 64)] == doctest::Approx(drawn[static_cast<size_t>(kPoints / 4)]).epsilon(0.01));
	CHECK(squeezed != drawn);

	// AN IMPORTED TABLE HAS NO PICTURE YET.
	rig.set(wt::Param::Table, static_cast<double>(wt::kImportedTable));
	CHECK(!rig.card()->tablePictureForTest()->drawable());
	CHECK(rig.card()->tablePictureForTest()->samplesForTest(kPoints).empty());
}

TEST_CASE("wavetable card: a drag across the picture draws the current section at the Position that was set, on every repaint, and no ghost of a modulation that is not there") {
	namespace wt = feathers::fx::fmsource;
	using feathers::ui::FmTablePicture;
	TableRig rig;
	rig.set(wt::Param::Table, 1.0);
	FmTablePicture* picture = rig.card()->tablePictureForTest();
	const float w = picture->width(), margin = FmTablePicture::kMargin;
	const auto at = [&](float fraction) { return margin + (w - 2.0f * margin) * fraction; };
	const auto event = [&](float x) {
		visage::MouseEvent e {};
		e.position = { x, 10.0f };
		e.button_id = visage::kMouseButtonLeft;
		e.button_state = visage::kMouseButtonLeft;
		return e;
	};
	// EVERY REPAINT DURING THE GESTURE is checked: the one Current section stands at the value just set, no Moved section exists, and no Frame is drawn where the current one is not.
	const auto check = [&](float fraction, const char* when) {
		CAPTURE(fraction);
		CAPTURE(when);
		const std::vector<FmTablePicture::Slice> slices = picture->surface(16, 64);
		int current = 0, moved = 0;
		for (const FmTablePicture::Slice& s : slices) {
			if (s.kind == FmTablePicture::Kind::Current) {
				++current;
				CHECK(s.at == doctest::Approx(fraction).epsilon(0.002));
			}
			moved += s.kind == FmTablePicture::Kind::Moved ? 1 : 0;
		}
		CHECK(current == 1);
		CHECK(moved == 0);
	};
	picture->processMouseDown(event(at(0.1f)));
	check(0.1f, "after the press");
	for (const float fraction : { 0.2f, 0.35f, 0.5f, 0.65f, 0.8f, 0.95f, 0.6f, 0.3f, 0.05f }) {
		picture->processMouseDrag(event(at(fraction)));
		check(fraction, "straight after the step");
		rig.f.head.lane(0)->drain();
		rig.f.stage.update();
		(void)rig.card()->updateContent();
		check(fraction, "after the lane took it");
	}
	picture->processMouseUp(event(at(0.05f)));
	check(0.05f, "after the release");
	// THE ENGINE'S NUMBER LAGS A HAND (published once a block): a plan whose dot sits at the last section is the ghost only while a route reaches Position and no hand holds it.
	feathers::ui::ModHandlePlan plan;
	plan.axes.push_back({});
	plan.axes.front().hasDot = true;
	plan.axes.front().dot = 1.0f;
	CHECK(FmTablePicture::movedSection(0.4, plan, true, false) == doctest::Approx(1.0));  // a route, no hand: the ghost stands where the engine has it
	CHECK(FmTablePicture::movedSection(0.4, plan, false, false) == doctest::Approx(0.4)); // no route reaches: the number is stale, no ghost
	CHECK(FmTablePicture::movedSection(0.4, plan, true, true) == doctest::Approx(0.4));   // the hand has it: no ghost
	CHECK(!picture->modulationReaches());
}

TEST_CASE("wavetable card: the picture draws what the voice outputs: with Remove Fundamental after a warp the folded wave loses its own first harmonic (the engine's function), a frame loses exactly its first harmonic with no warp, and Frame Normalize scales it by its gain") {
	namespace wt = feathers::fx::fmsource;
	namespace tables = feathers::wavetable;
	TableRig rig;
	rig.set(wt::Param::FrameNorm, 0.0); // these sections are compared with the raw frames; the Normalize check is its own
	rig.set(wt::Param::Table, 1.0); // Harmonic Build-up: frame 0 is one sine
	rig.set(wt::Param::Position, 0.0);
	const std::vector<float> source = tables::builtinSource(1);
	constexpr int kPoints = 256;
	const auto drawn = [&]() { return rig.card()->tablePictureForTest()->samplesForTest(kPoints); };
	// A FOLD AT THE FUNDAMENTAL: the picture shows the folded sine until the first harmonic is taken out; the voice subtracts at the read phase, so what it plays is nothing.
	size_t fold = 0;
	for (size_t i = 0; i < feathers::fx::fmsource::kWarpTypeCount; ++i) {
		if (std::string(feathers::fx::fmsource::kWarpTypes[i].name) == "Fold") {
			fold = i;
		}
	}
	REQUIRE(fold != 0);
	rig.set(wt::Param::Warp1Type, static_cast<double>(fold));
	rig.set(wt::Param::Warp1Amount, 0.8);
	double peakBefore = 0.0;
	for (const float v : drawn()) {
		peakBefore = std::max(peakBefore, static_cast<double>(std::abs(v)));
	}
	CHECK(peakBefore > 0.3); // not vacuous: the folded sine is drawn
	// REMOVE FUNDAMENTAL IS AFTER THE WARP: what the voice plays is the FOLDED sine, and the switch takes out the first harmonic of THAT (the engine's own function), at the note's phase. Not flat.
	const std::vector<float> folded = drawn();
	rig.set(wt::Param::RemoveFund, 1.0);
	const std::vector<float> after = drawn();
	std::array<tables::CycleWarp, 2> cycle {};
	cycle[0] = { feathers::fx::fmsource::kWarpTypes[fold].phase, 0.8f, 0.0f };
	tables::FirstHarmonicScratch scratch;
	const tables::FirstHarmonic h = tables::firstHarmonicOfCycle(*tables::builtinSet(1), 0.0f, 2, cycle, false, scratch);
	REQUIRE(std::abs(h.a) + std::abs(h.b) > 0.05f); // the folded sine still has a first harmonic of its own
	double wrong = 0.0, peakAfter = 0.0;
	for (int i = 0; i < kPoints; ++i) {
		double p = 2.0 * i / kPoints;
		p -= std::floor(p);
		const double expect = folded[static_cast<size_t>(i)] - (h.a * std::cos(2.0 * std::numbers::pi * p) + h.b * std::sin(2.0 * std::numbers::pi * p));
		wrong = std::max(wrong, std::abs(after[static_cast<size_t>(i)] - expect));
		peakAfter = std::max(peakAfter, static_cast<double>(std::abs(after[static_cast<size_t>(i)])));
	}
	CHECK(wrong < 1.0e-4);
	CHECK(peakAfter > 0.02); // not flat: the old before-the-warp subtraction drew nothing here
	// AND ITS FIRST HARMONIC IS GONE, measured on the drawn cycle itself (the first 128 points are one cycle).
	double ca = 0.0, sb = 0.0;
	for (int i = 0; i < kPoints / 2; ++i) {
		ca += after[static_cast<size_t>(i)] * std::cos(2.0 * std::numbers::pi * i / (kPoints / 2));
		sb += after[static_cast<size_t>(i)] * std::sin(2.0 * std::numbers::pi * i / (kPoints / 2));
	}
	CHECK(std::abs(ca * 2.0 / (kPoints / 2)) < 0.02);
	CHECK(std::abs(sb * 2.0 / (kPoints / 2)) < 0.02);
	// A FRAME BETWEEN TWO: the crossfade of the two frames each less its own first harmonic, restated from the source rows by a discrete Fourier sum.
	rig.set(wt::Param::Warp1Type, 0.0);
	rig.set(wt::Param::Position, 3.25 / 63.0);
	const auto without = [&](int frame, int x) {
		const float* row = source.data() + static_cast<size_t>(frame) * 2048;
		double c = 0.0, s = 0.0;
		for (int n = 0; n < 2048; ++n) {
			c += row[n] * std::cos(2.0 * std::numbers::pi * n / 2048.0);
			s += row[n] * std::sin(2.0 * std::numbers::pi * n / 2048.0);
		}
		return row[x] - 2.0 / 2048.0 * (c * std::cos(2.0 * std::numbers::pi * x / 2048.0) + s * std::sin(2.0 * std::numbers::pi * x / 2048.0));
	};
	rig.set(wt::Param::RemoveFund, 0.0);
	const std::vector<float> plain = drawn();
	rig.set(wt::Param::RemoveFund, 1.0);
	const std::vector<float> removed = drawn();
	double worst = 0.0, moved = 0.0;
	for (int i = 0; i < kPoints; ++i) {
		const int x = (2 * i * 2048 / kPoints) % 2048;
		const double expect = 0.75 * without(3, x) + 0.25 * without(4, x);
		worst = std::max(worst, std::abs(removed[static_cast<size_t>(i)] - expect));
		moved = std::max(moved, static_cast<double>(std::abs(removed[static_cast<size_t>(i)] - plain[static_cast<size_t>(i)])));
	}
	CHECK(worst < 2.0e-3);
	CHECK(moved > 1.0e-2);
	// FRAME NORMALIZE: a frame is scaled by its own levelling gain (Position 0 reads frame 0 alone), the table's own number.
	rig.set(wt::Param::RemoveFund, 0.0);
	rig.set(wt::Param::Position, 0.0);
	const std::vector<float> raw = drawn();
	rig.set(wt::Param::FrameNorm, 1.0);
	const std::vector<float> levelled = drawn();
	const float gain = tables::builtinSet(1)->frameGain(0);
	double off = 0.0, grew = 0.0;
	for (size_t i = 0; i < raw.size(); ++i) {
		off = std::max(off, static_cast<double>(std::abs(levelled[i] - gain * raw[i])));
		grew = std::max(grew, static_cast<double>(std::abs(levelled[i] - raw[i])));
	}
	CHECK(off < 1.0e-4);
	CHECK(std::abs(gain - 1.0f) > 0.05f); // not vacuous: this frame is scaled
	CHECK(grew > 1.0e-2);
}

#include "fx/wavetable/wavetable_user.h"

namespace {

/// A mono 32-bit float WAV of `samples`, written to `path`.
void writeWav(const std::string& path, const std::vector<float>& samples) {
	std::FILE* f = std::fopen(path.c_str(), "wb");
	REQUIRE(f != nullptr);
	const auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
	const auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
	const auto bytes = static_cast<uint32_t>(samples.size() * 4);
	std::fwrite("RIFF", 1, 4, f);
	u32(36 + bytes);
	std::fwrite("WAVEfmt ", 1, 8, f);
	u32(16);
	u16(3); // float
	u16(1);
	u32(48000);
	u32(192000);
	u16(4);
	u16(32);
	std::fwrite("data", 1, 4, f);
	u32(bytes);
	std::fwrite(samples.data(), 4, samples.size(), f);
	std::fclose(f);
}

} // namespace

TEST_CASE("wavetable import: a WAV of two frames becomes the card's table and its picture, one frame greys Position and says why, a bad length is refused in words, and Imported with nothing says there is none") {
	namespace wt = feathers::fx::fmsource;
	TableRig rig;
	rig.set(wt::Param::FrameNorm, 0.0); // these sections are compared with the raw frames; the Normalize check is its own
	const std::string dir = std::filesystem::temp_directory_path().string();
	const std::string two = dir + "/fm_card_two.wav", one = dir + "/fm_card_one.wav", odd = dir + "/fm_card_odd.wav";
	// FRAME 0 a sine of half height, frame 1 the third partial: both DC-free and under 1, so the import changes neither.
	std::vector<float> frames(4096);
	for (size_t i = 0; i < 2048; ++i) {
		const double turn = static_cast<double>(i) / 2048.0;
		frames[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * turn));
		frames[2048 + i] = static_cast<float>(0.25 * std::sin(6.0 * kPi * turn));
	}
	writeWav(two, frames);
	writeWav(one, std::vector<float>(frames.begin(), frames.begin() + 2048));
	writeWav(odd, std::vector<float>(frames.begin(), frames.begin() + 3000));

	// NOTHING IMPORTED: no picture, words in its place, Position greyed with the reason, the drag taking nothing.
	rig.set(wt::Param::Table, static_cast<double>(wt::kImportedTable));
	feathers::ui::FmSourceCard* card = rig.card();
	CHECK(card->tablePictureForTest()->samplesForTest(64).empty());
	CHECK(card->tablePictureForTest()->emptyTextForTest() == "No table imported");
	CHECK(!card->positionKnobForTest()->enabled());
	CHECK(says(feathers::ui::hoverText(*card->positionKnobForTest(), { 1.0f, 1.0f }), "No table has been imported"));

	rig.set(wt::Param::Table, 0.0);
	REQUIRE(rig.card()->importTable(two));
	rig.f.head.lane(0)->drain();
	CHECK(rig.field(wt::Param::Table) == static_cast<float>(wt::kImportedTable));
	CHECK(says(rig.f.tray.text(), "Imported fm_card_two"));
	CHECK(says(rig.f.tray.text(), "2 frames"));
	rig.set(wt::Param::Position, 0.5);
	card = rig.card();
	CHECK(card->positionKnobForTest()->enabled());
	CHECK(card->tablePictureForTest()->emptyTextForTest().empty());
	const std::vector<float> drawn = card->tablePictureForTest()->samplesForTest(256);
	REQUIRE(drawn.size() == 256);
	for (const int i : { 5, 20, 50, 77, 111 }) {
		CAPTURE(i);
		const double turn = 2.0 * i / 256.0;
		CHECK(std::abs(drawn[static_cast<size_t>(i)] - (0.25 * std::sin(2.0 * kPi * turn) + 0.125 * std::sin(6.0 * kPi * turn))) < 2.0e-3);
	}

	CHECK(!card->importTable(odd));
	CHECK(says(rig.f.tray.text(), "2048"));
	CHECK(rig.card()->tablePictureForTest()->samplesForTest(256) == drawn); // a refusal leaves the table as it was

	REQUIRE(card->importTable(one));
	rig.f.head.lane(0)->drain();
	card = rig.card();
	CHECK(!card->positionKnobForTest()->enabled());
	CHECK(says(feathers::ui::hoverText(*card->positionKnobForTest(), { 1.0f, 1.0f }), "one frame"));
	CHECK(std::abs(card->tablePictureForTest()->samplesForTest(256)[32] - 0.5 * std::sin(2.0 * kPi * 0.25)) < 2.0e-3);
	// A BUILT-IN AGAIN moves as before.
	rig.set(wt::Param::Table, 0.0);
	CHECK(rig.card()->positionKnobForTest()->enabled());
	std::filesystem::remove(two);
	std::filesystem::remove(one);
	std::filesystem::remove(odd);
}

TEST_CASE("wavetable card: the picture is a surface of the table: sections back to front, one cycle each, the current one at Position and a bounded count of points") {
	namespace wt = feathers::fx::fmsource;
	using feathers::ui::FmTablePicture;
	// THE BOUNDS: what a repaint costs for any table, restated from the numbers the header gives.
	static_assert(FmTablePicture::kMaxSlices * FmTablePicture::kMaxPoints <= 4096);
	CHECK(FmTablePicture::sliceCount(256, 104.0f) == 10); // (104 - 16 - 8) * 0.32 / 2.5 sections fit
	CHECK(FmTablePicture::sliceCount(256, 4000.0f) == FmTablePicture::kMaxSlices);
	CHECK(FmTablePicture::sliceCount(3, 104.0f) == 3);
	CHECK(FmTablePicture::sliceCount(1, 104.0f) == 1);
	CHECK(FmTablePicture::pointCount(1000.0f) == FmTablePicture::kMaxPoints);
	CHECK(FmTablePicture::pointCount(10.0f) == 24);

	TableRig rig;
	rig.set(wt::Param::FrameNorm, 0.0); // these sections are compared with the raw frames; the Normalize check is its own
	const std::string path = std::filesystem::temp_directory_path().string() + "/fm_card_surface.wav";
	std::vector<float> frames(4096);
	for (size_t i = 0; i < 2048; ++i) {
		const double turn = static_cast<double>(i) / 2048.0;
		frames[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * turn));
		frames[2048 + i] = static_cast<float>(0.25 * std::sin(6.0 * kPi * turn));
	}
	writeWav(path, frames);
	REQUIRE(rig.card()->importTable(path));
	rig.f.head.lane(0)->drain();
	rig.set(wt::Param::Position, 0.25);
	FmTablePicture* picture = rig.card()->tablePictureForTest();
	const std::vector<FmTablePicture::Slice> surface = picture->surface(2, 65);
	// TWO FRAMES, TWO SECTIONS AND THE CURRENT ONE, deepest first; the current one stands between them.
	REQUIRE(surface.size() == 3);
	CHECK(surface[0].kind == FmTablePicture::Kind::Frame);
	CHECK(surface[0].at == 1.0f);
	CHECK(surface[1].kind == FmTablePicture::Kind::Current);
	CHECK(surface[1].at == 0.25f);
	CHECK(surface[2].kind == FmTablePicture::Kind::Frame);
	CHECK(surface[2].at == 0.0f);
	for (const auto& s : surface) {
		REQUIRE(s.y.size() == 65);
	}
	// EACH SECTION IS THE TABLE READ AT ITS POSITION (restated from the two frames written above), one cycle across, the last point at the cycle's end.
	for (const int i : { 3, 16, 32, 48, 60, 64 }) {
		CAPTURE(i);
		const double turn = static_cast<double>(i) / 64.0;
		const double a = 0.5 * std::sin(2.0 * kPi * turn), b = 0.25 * std::sin(6.0 * kPi * turn);
		CHECK(std::abs(surface[2].y[static_cast<size_t>(i)] - a) < 2.0e-3);
		CHECK(std::abs(surface[0].y[static_cast<size_t>(i)] - b) < 2.0e-3);
		CHECK(std::abs(surface[1].y[static_cast<size_t>(i)] - (0.75 * a + 0.25 * b)) < 2.0e-3);
	}
	// A SINGLE-FRAME TABLE is one section and the current one; the bound holds for a long one (the built-in 'Shapes').
	rig.set(wt::Param::Table, 0.0);
	picture = rig.card()->tablePictureForTest();
	const auto big = picture->surface(FmTablePicture::sliceCount(256, 104.0f), FmTablePicture::kMaxPoints);
	CHECK(big.size() <= static_cast<size_t>(FmTablePicture::kMaxSlices) + 2);
	size_t current = 0;
	float lastAt = 2.0f;
	for (const auto& s : big) {
		current += s.kind == FmTablePicture::Kind::Current ? 1 : 0;
		CHECK(s.at <= lastAt); // back to front
		lastAt = s.at;
		CHECK(s.y.size() == static_cast<size_t>(FmTablePicture::kMaxPoints));
	}
	CHECK(current == 1);
	std::filesystem::remove(path);
}


TEST_CASE("fm: a capture of the Engine rail under V5 and under FM (FEATHERS_FM_CAPTURE_DIR names where, and unset writes nothing)") {
	const char* dir = std::getenv("FEATHERS_FM_CAPTURE_DIR");
	if (dir == nullptr) {
		return;
	}
	for (const OscType engine : { OscType::V5, OscType::Fm }) {
		const int w = static_cast<int>(feathers::ui::EngineRail::kWidth), h = 640;
		visage::ApplicationEditor editor;
		editor.setBounds(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
		editor.setWindowless(w, h);
		if (!visage::Renderer::instance().supported()) {
			MESSAGE("SKIP no renderer");
			return;
		}
		editor.onDraw() = [&editor](visage::Canvas& canvas) {
			canvas.setColor(feathers::ui::kVoid);
			canvas.fill(0.0f, 0.0f, editor.width(), editor.height());
		};
		ParamBridge bridge;
		feathers::BridgeDeviceHost deviceHost { bridge };
		feathers::ui::WidgetRegistry registry;
		feathers::ui::EngineRail rail(bridge, registry);
		editor.addChild(&rail);
		rail.setBounds(0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h));
		bridge.refresh();
		feathers::ParamSet params;
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(engine));
		params.setBase(static_cast<clap_id>(ParamId::StackCount), 4.0);
		bridge.publish(params);
		bridge.refresh();
		rail.refreshEnablement();
		for (int i = 0; i < 6; ++i) {
			editor.redrawAll();
			editor.drawWindow();
		}
		const visage::Screenshot& shot = editor.takeScreenshot();
		shot.save(std::string(dir) + (engine == OscType::Fm ? "/rail_fm.png" : "/rail_v5.png"));
		editor.removeChild(&rail);
	}
}


TEST_CASE("fm warp: the card's wave picture shows Hard sync (a read restarting 1 + 7a times faster) and Flip (the sign turned over from 1 - a), as the voice's edge warps make them") {
	FmFixture f;
	constexpr int kPoints = 400;
	REQUIRE(std::string(fs::kWarpTypes[14].name) == "Hard sync");
	REQUIRE(std::string(fs::kWarpTypes[15].name) == "Flip");
	const std::vector<float> plain = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	f.head.setSource(0, fs::Param::Warp1Type, 14.0);
	f.head.setSource(0, fs::Param::Warp1Amount, 0.5);
	f.head.lane(0)->drain();
	f.stage.update();
	const std::vector<float> synced = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	for (const int i : { 7, 31, 63, 99, 150, 260, 391 }) {
		CAPTURE(i);
		const double p = std::fmod(2.0 * i / kPoints, 1.0);
		const double read = 4.5 * p - std::floor(4.5 * p); // the default source is a sine
		CHECK(std::abs(synced[static_cast<size_t>(i)] - std::sin(2.0 * kPi * read)) < 0.01);
	}
	f.head.setSource(0, fs::Param::Warp1Type, 15.0);
	f.head.setSource(0, fs::Param::Warp1Amount, 0.25);
	f.head.lane(0)->drain();
	f.stage.update();
	const std::vector<float> flipped = f.card(0)->pictureForTest()->samplesForTest(kPoints);
	for (const int i : { 7, 31, 63, 99, 150, 260, 391 }) {
		CAPTURE(i);
		const double p = std::fmod(2.0 * i / kPoints, 1.0);
		CHECK(std::abs(flipped[static_cast<size_t>(i)] - (p >= 0.75 ? -1.0 : 1.0) * plain[static_cast<size_t>(i)]) < 1.0e-4);
	}
	CHECK(synced != plain);
	CHECK(flipped != plain);
}

TEST_CASE("fm card: the Stack boxes are the editor's road to the keys: a value set through the box's own control is the lane's Count, Detune and Spread, which the oscillator's slot carries as its parts") {
	FmFixture f;
	feathers::ui::FmSourceCard* card = f.card(0);
	const fs::Param keys[3] = { fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread };
	const double set[3] = { 4.0, 31.0, 0.6 };
	for (size_t i = 0; i < 3; ++i) {
		REQUIRE(card->stackBoxForTest(i) != nullptr);
		device::Modulatable& control = card->stackBoxForTest(i)->control();
		control.beginGesture();
		control.setValue(set[i]);
		control.endGesture();
	}
	f.head.lane(0)->drain();
	const DeviceInstanceId source = f.head.source(0);
	fs::Row row {};
	for (size_t i = 0; i < row.size(); ++i) {
		row[i] = f.head.lane(0)->fieldAt(source, i);
	}
	for (size_t i = 0; i < 3; ++i) {
		CAPTURE(i);
		CHECK(std::abs(static_cast<double>(row[static_cast<size_t>(keys[i])]) - set[i]) < 1.0e-5);
	}
	const fmx::SlotControls c = fs::slotControlsOf(fs::stateOf(row, row.size()));
	CHECK(c.parts == 4);
	CHECK(c.detuneCents == doctest::Approx(31.0f));
	CHECK(c.spread == doctest::Approx(0.6f));
}

TEST_CASE("fm card: the Oscillator's Wavetable kind shows its Table box beside Kind, the surface, Import, Position and the two switches, and the other kinds show none of them (hidden, not greyed)") {
	FmFixture f;
	f.kind(0, 4); // Wavetable
	feathers::ui::FmSourceCard* card = f.card(0);
	CHECK(f.stage.kindForTest(0) == 4);
	const auto shown = [&](fs::Param p) {
		visage::Frame* w = card->widgetForTest(p);
		REQUIRE(w != nullptr);
		return w->isVisible();
	};
	for (const fs::Param p : { fs::Param::Table, fs::Param::Position, fs::Param::RemoveFund, fs::Param::FrameNorm, fs::Param::Kind, fs::Param::Level }) {
		CAPTURE(fs::kParamDescs[static_cast<size_t>(p)].key);
		CHECK(shown(p));
	}
	CHECK(card->tablePictureForTest()->isVisible());
	CHECK(!card->pictureForTest()->isVisible());
	CHECK(card->importChipForTest()->isVisible());
	CHECK(!shown(fs::Param::Phase));
	CHECK(card->positionKnobForTest()->isVisible());
	CHECK(card->frameOfForTest(static_cast<size_t>(fs::Param::Position)) == card->positionKnobForTest());
	// THE PITCH AND THE RATIO STAY: the kind has a pitch of its own.
	for (const fs::Param p : { fs::Param::PitchOct, fs::Param::PitchSemi, fs::Param::Coarse, fs::Param::Fine, fs::Param::RatioNum, fs::Param::RatioDen, fs::Param::StackCount }) {
		CAPTURE(fs::kParamDescs[static_cast<size_t>(p)].key);
		CHECK(shown(p));
	}
	// NO CONTROL STANDS OVER ANOTHER: the Table box, Kind and Import share one row without overlapping.
	const visage::Bounds kind = card->widgetForTest(fs::Param::Kind)->bounds(), table = card->widgetForTest(fs::Param::Table)->bounds(), imp = card->importChipForTest()->bounds();
	CHECK(kind.right() <= table.x());
	CHECK(table.right() <= imp.x());
	CHECK(table.width() > 20.0f);
	// A KIND THAT IS NOT A TABLE HIDES THEM ALL, the picture back to the wave.
	for (const int k : { 1, 2, 3 }) {
		f.kind(0, k);
		card = f.card(0);
		CAPTURE(k);
		for (const fs::Param p : { fs::Param::Table, fs::Param::Position, fs::Param::RemoveFund, fs::Param::FrameNorm }) {
			CHECK(!shown(p));
		}
		CHECK(!card->tablePictureForTest()->isVisible());
		CHECK(!card->importChipForTest()->isVisible());
	}
	f.kind(0, 1);
	card = f.card(0);
	CHECK(card->pictureForTest()->isVisible());
	CHECK(shown(fs::Param::Phase));
}

TEST_CASE("fm card: the ratio is one cell \"n : d\" of two integer fields: a drag moves each by whole numbers, a typed entry sets it, both stay in 1 to 32, and the two write the ratio's own keys") {
	FmFixture f;
	f.kind(0, 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	const auto field = [&](fs::Param p) { return f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(p)); };
	feathers::ui::ValueBox* box[2] = { card->ratioBoxForTest(0), card->ratioBoxForTest(1) };
	const fs::Param key[2] = { fs::Param::RatioNum, fs::Param::RatioDen };
	REQUIRE(box[0] != nullptr);
	REQUIRE(box[1] != nullptr);
	// ONE CELL holds both, n then d with the colon between, both inside it and visible.
	visage::Frame* cell = card->frameOfForTest(static_cast<size_t>(fs::Param::RatioNum));
	REQUIRE(cell != nullptr);
	CHECK(cell == card->frameOfForTest(static_cast<size_t>(fs::Param::RatioDen)));
	CHECK(cell->isVisible());
	CHECK(box[0]->x() + box[0]->width() < box[1]->x()); // the colon's width between
	CHECK(box[1]->x() + box[1]->width() <= cell->width() + 0.5f);
	CHECK(cell->height() == doctest::Approx(feathers::ui::FmSourceCard::kBoxHeight));
	CHECK(box[0]->height() == doctest::Approx(feathers::ui::FmSourceCard::kBoxHeight - 2.0f)); // inside the cell's outline
	for (int i = 0; i < 2; ++i) {
		CAPTURE(i);
		CHECK(field(key[i]) == 1.0f); // the default is 1 : 1
		// A DRAG UP lands on a whole number above 1, and the other field is untouched.
		feathers::ui::ValueBox& b = *box[i];
		const float x = b.width() * 0.5f;
		b.processMouseDown(at(x, 10.0f));
		b.processMouseDrag(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		b.processMouseUp(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		const double v = field(key[i]);
		CHECK(v > 1.0);
		CHECK(v == doctest::Approx(std::round(v)).epsilon(1.0e-9));
		CHECK(field(key[1 - i]) == (i == 1 ? field(key[0]) : 1.0f));
		// FAR UP clamps at 32, far down at 1.
		b.processMouseDown(at(x, 10.0f));
		b.processMouseDrag(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 20.0f));
		b.processMouseUp(at(x, 10.0f - feathers::ui::ValueBox::kDragRange * 20.0f));
		CHECK(field(key[i]) == 32.0f);
		b.processMouseDown(at(x, 10.0f));
		b.processMouseDrag(at(x, 10.0f + feathers::ui::ValueBox::kDragRange * 20.0f));
		b.processMouseUp(at(x, 10.0f + feathers::ui::ValueBox::kDragRange * 20.0f));
		CHECK(field(key[i]) == 1.0f);
		// TYPED ENTRY: a triple-click opens the field, "7" and Return set 7; an entry past the range clamps to 32.
		const auto typed = [&](const char* text) {
			b.processMouseDown(at(x, 8.0f));
			b.processMouseUp(at(x, 8.0f));
			b.processMouseDown(doubleClickAt(x, 8.0f));
			b.processMouseUp(at(x, 8.0f));
			b.processMouseDown(tripleClickAt(x, 8.0f));
			b.processMouseUp(at(x, 8.0f));
			feathers::ui::TextField* tf = b.typeInField();
			REQUIRE(tf != nullptr);
			REQUIRE(tf->editing());
			tf->processTextInput(text);
			tf->processKeyPress(visage::KeyEvent { visage::KeyCode::Return, 0, true });
		};
		typed("7");
		CHECK(field(key[i]) == 7.0f);
		typed("40");
		CHECK(field(key[i]) == 32.0f);
		typed("3");
		CHECK(field(key[i]) == 3.0f);
		// SET BACK to 1 for the other field.
		b.processMouseDown(at(x, 10.0f));
		b.processMouseDrag(at(x, 10.0f + feathers::ui::ValueBox::kDragRange * 20.0f));
		b.processMouseUp(at(x, 10.0f + feathers::ui::ValueBox::kDragRange * 20.0f));
	}
}

TEST_CASE("fm card: in the rack the Oscillator's card holds the unit's 336 at its own width in every kind, the warps under the controls, none of its controls over another, and the Poly chip is on the card") {
	FmFixture f;
	for (const int k : { 1, 2, 3, 4, static_cast<int>(fs::Kind::Sample) + 1 }) { // every kind, the Sample's too
		CAPTURE(k);
		f.kind(0, k);
		feathers::ui::FmSourceCard* card = f.card(0);
		card->setPlace(-1, feathers::ui::FmLaneSends {});
		card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
		const float width = card->laneExtent(feathers::ui::kCardUnitHeight);
		CHECK(width == doctest::Approx(feathers::ui::FmSourceCard::kRackWidth));
		card->setBounds(0.0f, 0.0f, width, feathers::ui::kCardUnitHeight);
		card->resized();
		(void)card->updateContent();
		CHECK(card->laneHeightAt(width) <= feathers::ui::kCardUnitHeight);
		std::vector<visage::Frame*> frames;
		for (visage::Frame* c : card->children()) {
			if (c->isVisible() && c->width() > 0.0f && c->height() > 0.0f) {
				frames.push_back(c);
			}
		}
		REQUIRE(frames.size() > 3);
		const visage::Bounds body = card->ownFrame().body;
		// BY VALUE: no frame reaches past the card's own bottom (the unit's height), whatever the body's bounds say.
		for (const visage::Frame* fr : frames) {
			CHECK(fr->bounds().bottom() <= feathers::ui::kCardUnitHeight + 0.01f);
		}
		for (size_t i = 0; i < frames.size(); ++i) {
			const visage::Bounds a = frames[i]->bounds();
			CHECK(a.x() >= body.x() - 0.5f);
			CHECK(a.y() >= body.y() - 0.5f);
			CHECK(a.right() <= body.right() + 0.5f);
			CHECK(a.bottom() <= body.bottom() + 0.5f);
			for (size_t j = i + 1; j < frames.size(); ++j) {
				const visage::Bounds b = frames[j]->bounds();
				const bool apart = a.right() <= b.x() + 0.5f || b.right() <= a.x() + 0.5f || a.bottom() <= b.y() + 0.5f || b.bottom() <= a.y() + 0.5f;
				// THE FILE'S NAME AND LOAD ARE DRAWN OVER THE PLOT, by design: they overlap it (and are inside it), and nothing else.
				const visage::Frame* strip = card->sampleStripForTest();
				const auto overlay = [&](const visage::Frame* fr) { return fr == card->sampleLineFrameForTest() || fr == card->loadChipForTest(); };
				if (overlay(frames[i]) != overlay(frames[j]) && (frames[i] == strip || frames[j] == strip)) {
					const visage::Bounds inner = overlay(frames[i]) ? a : b;
					const visage::Bounds outer = overlay(frames[i]) ? b : a;
					CHECK(inner.x() >= outer.x() - 0.01f);
					CHECK(inner.right() <= outer.right() + 0.01f);
					CHECK(inner.y() >= outer.y() - 0.01f);
					CHECK(inner.bottom() <= outer.bottom() + 0.01f);
					continue;
				}
				CHECK(apart);
			}
		}
		// THE WARPS STAND UNDER THE CONTROLS (a cell each, across the card), and a shaping warp is live there.
		for (size_t w = 0; w < 2; ++w) {
			REQUIRE(card->warpCellForTest(w)->isVisible());
			CHECK(card->warpCellForTest(w)->bounds().bottom() <= body.bottom() + 0.5f);
			CHECK(card->warpCellForTest(w)->y() > card->widgetForTest(fs::Param::Level)->y());
		}
		CHECK(card->polyChipForTest()->isVisible());
		CHECK(card->polyChipForTest()->on()); // the default is Poly on
	}
	// A SHAPING WARP IS HEARD IN THE RACK (it bends the oscillator's own read), a routed one has nothing to hear.
	f.kind(0, 1);
	f.head.setSource(0, fs::Param::Warp1Type, 4.0); // Bend
	feathers::ui::FmSourceCard* card = f.card(0);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	(void)card->updateContent();
	CHECK(card->warpAmountLiveForTest(0));
	CHECK(card->warpBoxForTest(0)->live()); // its menu opens in the rack, offering the shaping types
	f.head.setSource(0, fs::Param::Warp1Type, 1.0); // PM
	card = f.card(0);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	CHECK(!card->warpAmountLiveForTest(0));
}

TEST_CASE("fm card: a capture of the Oscillator's card in the rack lane, 240 wide by the unit's 336, in the Wavetable and Basic Shapes kinds (FEATHERS_FM_CAPTURE_DIR names where and FEATHERS_FM_CAPTURE_SCALE how large, and with no directory nothing is written)") {
	const char* dir = std::getenv("FEATHERS_FM_CAPTURE_DIR");
	if (dir == nullptr || *dir == 0) {
		return;
	}
	const char* scaleText = std::getenv("FEATHERS_FM_CAPTURE_SCALE");
	const float scale = scaleText != nullptr ? static_cast<float>(std::atof(scaleText)) : 1.0f;
	for (const int k : { 4, 1 }) {
		visage::ApplicationEditor editor;
		const float w = 260.0f, h = 356.0f;
		editor.setBounds(0.0f, 0.0f, w, h);
		editor.setDpiScale(scale);
		const int pw = static_cast<int>(std::lround(w * scale));
		editor.setWindowless(static_cast<int>(w), static_cast<int>(h)); // logical size: the capture comes back `scale` times as large
		if (!visage::Renderer::instance().supported()) {
			MESSAGE("SKIP no renderer");
			return;
		}
		editor.onDraw() = [&editor](visage::Canvas& canvas) {
			canvas.setColor(ui::kVoid);
			canvas.fill(0.0f, 0.0f, editor.width(), editor.height());
		};
		FmFixture f;
		f.kind(0, k);
		f.head.setSource(0, fs::Param::StackCount, 4.0); // the stack's parts show as faint copies on the picture
		f.head.setSource(0, fs::Param::StackDetune, 40.0);
		f.head.setSource(0, fs::Param::Warp1Type, 11); // Fold, with its Variation (bias) in the cell
		f.head.setSource(0, fs::Param::Warp1Amount, 0.5);
		f.head.setSource(0, fs::Param::Warp1Var, 0.4);
		feathers::ui::FmSourceCard* card = f.card(0);
		visage::Frame* home = card->parent();
		editor.addChild(card);
		card->setPlace(-1, feathers::ui::FmLaneSends {});
		card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
		card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		card->resized();
		(void)card->updateContent();
		for (int i = 0; i < 6; ++i) {
			editor.redrawAll();
			editor.drawWindow();
		}
		const visage::Screenshot& shot = editor.takeScreenshot();
		REQUIRE(shot.width() == pw);
		shot.save(std::string(dir) + (k == 4 ? "/fm_rack_table.png" : "/fm_rack_basic.png"));
		home->addChild(card); // back where it was owned, so the stage tears it down
	}
}

TEST_CASE("fm card: a change of Kind tells the lane its extent changed at once, in every kind and both directions, and the card's needed height is the one it lays out in (a vertical lane's slot)") {
	FmFixture f;
	f.kind(0, 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Vertical);
	int told = 0;
	card->onFoldChanged = [&told] { ++told; };
	const auto kindOf = [](int k) { return k; };
	for (const int from : { 1, 2, 3, 4 }) {
		for (const int to : { 1, 2, 3, 4 }) {
			CAPTURE(from);
			CAPTURE(to);
			f.head.setSource(0, fs::Param::Kind, static_cast<double>(kindOf(from) - 1));
			f.head.lane(0)->drain();
			(void)card->updateContent();
			told = 0;
			f.head.setSource(0, fs::Param::Kind, static_cast<double>(kindOf(to) - 1));
			f.head.lane(0)->drain();
			(void)card->updateContent();
			CHECK(told == (from != to ? 1 : 0)); // once per change, none for none
			// THE HEIGHT THE LANE WOULD NOW GIVE THE CARD holds every control: each visible child lies inside it.
			const float height = card->laneHeight();
			CHECK(height == doctest::Approx(card->openHeightFor(to - 1)).epsilon(1.0e-4));
			card->setBounds(0.0f, 0.0f, card->width(), height);
			card->resized();
			for (const visage::Frame* c : card->children()) {
				if (c->isVisible() && c->height() > 0.0f) {
					CHECK(c->bounds().bottom() <= height + 0.5f);
				}
			}
		}
	}
	// THE TALLER KIND IS TALLER: Wavetable (4) against Sub (3).
	f.head.setSource(0, fs::Param::Kind, 2.0);
	f.head.lane(0)->drain();
	(void)card->updateContent();
	const float sub = card->laneHeight();
	f.head.setSource(0, fs::Param::Kind, 3.0);
	f.head.lane(0)->drain();
	(void)card->updateContent();
	CHECK(card->laneHeight() > sub + 50.0f);
}

TEST_CASE("fm card: the stack is drawn on both pictures as faint copies of the cycle: none for one part, one either side for two, at most eight, further apart with more detune, and still four with Poly off") {
	namespace sd = feathers::ui;
	// THE OFFSETS, restated: a stack of N parts shows min(N, 8) positions spread symmetrically over [-reach, +reach], the middle of an odd stack being the cycle itself.
	CHECK(sd::StackDepiction::offsets(1, 10.0).empty());
	const std::vector<double> two = sd::StackDepiction::offsets(2, 10.0);
	REQUIRE(two.size() == 2);
	CHECK(two[0] == doctest::Approx(-two[1]));
	CHECK(sd::StackDepiction::offsets(3, 10.0).size() == 2); // the middle is the cycle
	CHECK(sd::StackDepiction::offsets(5, 10.0).size() == 4);
	CHECK(sd::StackDepiction::offsets(8, 10.0).size() == 8);
	CHECK(sd::StackDepiction::offsets(64, 10.0).size() == 8); // capped at eight, an even number of positions so none is the middle
	const double narrow = sd::StackDepiction::offsets(2, 10.0)[1], wide = sd::StackDepiction::offsets(2, 90.0)[1];
	CHECK(wide > narrow);
	CHECK(wide <= sd::StackDepiction::kWidest + 1.0e-12);
	// THE CARD FEEDS BOTH PICTURES from the row: Count and Detune, Poly off or on.
	FmFixture f;
	for (const int kindSlot : { 1, 4 }) {
		CAPTURE(kindSlot);
		f.kind(0, kindSlot);
		f.head.setSource(0, fs::Param::StackCount, 1.0);
		feathers::ui::FmSourceCard* card = f.card(0);
		CHECK(card->pictureForTest()->stackCopiesForTest() == 0);
		CHECK(card->tablePictureForTest()->stackCopiesForTest() == 0);
		f.head.setSource(0, fs::Param::StackCount, 4.0);
		f.head.setSource(0, fs::Param::StackDetune, 30.0);
		card = f.card(0);
		CHECK(card->pictureForTest()->stackCopiesForTest() == 4);
		CHECK(card->tablePictureForTest()->stackCopiesForTest() == 4);
		f.head.setSource(0, fs::Param::Poly, 0.0);
		card = f.card(0);
		CHECK(card->pictureForTest()->stackCopiesForTest() == 4); // a Poly-off Oscillator plays its stack, so the pictures draw it
		CHECK(card->tablePictureForTest()->stackCopiesForTest() == 4);
		f.head.setSource(0, fs::Param::Poly, 1.0);
	}
	// A COPY IS THE CYCLE READ LATER: the wave picture's copy at offset o is its own cycle shifted by o turns (a sine: sin(2 pi (p + o))).
	f.kind(0, 1);
	f.head.setSource(0, fs::Param::Sine, 1.0);
	f.head.setSource(0, fs::Param::Triangle, 0.0);
	f.head.setSource(0, fs::Param::Saw, 0.0);
	f.head.setSource(0, fs::Param::Square, 0.0);
	feathers::ui::FmSourceCard* card = f.card(0);
	const std::vector<float> shifted = card->pictureForTest()->samplesAt(400, 0.1);
	for (int i = 0; i < 400; i += 7) {
		CHECK(std::abs(shifted[static_cast<size_t>(i)] - static_cast<float>(std::sin(2.0 * kPi * (2.0 * i / 400 + 0.1)))) < 2.0e-3f);
	}
}

namespace {
/// A PATCH SAVED BY AN OLDER BUILD with the removed Wavetable device in lane A (the bytes e7's wavetable-kind cases load).
const uint8_t kOldWavetablePatchBytes[] = {
	73,67,66,49,1,0,4,0,0,0,234,2,0,0,123,34,102,111,114,109,97,116,34,58,
	34,102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,34,109,97,106,111,114,34,58,
	49,44,34,99,104,97,105,110,115,34,58,91,91,123,34,116,97,103,34,58,34,119,97,118,
	101,116,97,98,108,34,44,34,105,100,34,58,49,44,34,115,99,104,101,109,97,34,58,49,
	44,34,118,105,101,119,34,58,48,44,34,118,97,108,117,101,115,34,58,123,34,119,116,95,
	101,110,97,98,108,101,100,34,58,34,79,110,34,44,34,119,116,95,108,101,118,101,108,34,
	58,49,44,34,119,116,95,112,105,116,99,104,95,111,99,116,34,58,48,44,34,119,116,95,
	112,105,116,99,104,95,115,101,109,105,34,58,48,44,34,119,116,95,99,111,97,114,115,101,
	34,58,48,44,34,119,116,95,102,105,110,101,34,58,48,44,34,119,116,95,116,97,98,108,
	101,34,58,34,79,100,100,45,69,118,101,110,34,44,34,119,116,95,112,111,115,105,116,105,
	111,110,34,58,48,46,53,44,34,119,116,95,112,111,108,121,34,58,34,79,110,34,44,34,
	119,116,95,119,97,114,112,49,95,116,121,112,101,34,58,34,79,102,102,34,44,34,119,116,
	95,119,97,114,112,49,95,97,109,111,117,110,116,34,58,48,46,53,44,34,119,116,95,119,
	97,114,112,49,95,105,110,34,58,34,78,111,114,109,97,108,34,44,34,119,116,95,119,97,
	114,112,49,95,118,97,114,34,58,48,44,34,119,116,95,119,97,114,112,50,95,116,121,112,
	101,34,58,34,79,102,102,34,44,34,119,116,95,119,97,114,112,50,95,97,109,111,117,110,
	116,34,58,48,44,34,119,116,95,119,97,114,112,50,95,105,110,34,58,34,78,111,114,109,
	97,108,34,44,34,119,116,95,119,97,114,112,50,95,118,97,114,34,58,48,44,34,119,116,
	95,114,101,109,111,118,101,95,102,117,110,100,34,58,34,79,102,102,34,44,34,119,116,95,
	102,114,97,109,101,95,110,111,114,109,34,58,34,79,110,34,44,34,119,116,95,114,97,116,
	105,111,95,110,117,109,34,58,49,44,34,119,116,95,114,97,116,105,111,95,100,101,110,34,
	58,49,44,34,119,116,95,115,116,97,99,107,95,99,111,117,110,116,34,58,49,44,34,119,
	116,95,115,116,97,99,107,95,100,101,116,117,110,101,34,58,49,48,44,34,119,116,95,115,
	116,97,99,107,95,115,112,114,101,97,100,34,58,48,125,44,34,98,111,100,121,34,58,110,
	117,108,108,125,93,93,44,34,114,111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,
	111,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,
	105,112,111,108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,
	93,44,34,109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,
	48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,
	34,99,97,110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,
	108,108,97,112,115,101,100,34,58,102,97,108,115,101,125,125,1,0,225,0,0,0,123,34,
	102,111,114,109,97,116,34,58,34,102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,
	34,109,97,106,111,114,34,58,49,44,34,99,104,97,105,110,115,34,58,91,93,44,34,114,
	111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,111,115,34,58,91,48,44,48,44,
	48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,105,112,111,108,97,114,34,58,91,
	48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,84,
	121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,
	34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,34,44,34,34,44,34,34,44,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,34,99,97,110,118,97,115,34,58,
	123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,108,108,97,112,115,101,100,34,58,
	102,97,108,115,101,125,125,2,0,225,0,0,0,123,34,102,111,114,109,97,116,34,58,34,
	102,101,97,116,104,101,114,115,46,114,97,99,107,34,44,34,109,97,106,111,114,34,58,49,
	44,34,99,104,97,105,110,115,34,58,91,93,44,34,114,111,117,116,101,115,34,58,91,93,
	44,34,109,97,99,114,111,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,
	44,48,93,44,34,98,105,112,111,108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,
	44,48,44,48,44,48,93,44,34,109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,
	48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,
	101,115,34,58,91,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,
	34,44,34,34,93,44,34,99,97,110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,
	58,48,44,34,99,111,108,108,97,112,115,101,100,34,58,102,97,108,115,101,125,125,3,0,
	225,0,0,0,123,34,102,111,114,109,97,116,34,58,34,102,101,97,116,104,101,114,115,46,
	114,97,99,107,34,44,34,109,97,106,111,114,34,58,49,44,34,99,104,97,105,110,115,34,
	58,91,93,44,34,114,111,117,116,101,115,34,58,91,93,44,34,109,97,99,114,111,115,34,
	58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,98,105,112,111,
	108,97,114,34,58,91,48,44,48,44,48,44,48,44,48,44,48,44,48,44,48,93,44,34,
	109,97,99,114,111,84,121,112,101,115,34,58,91,48,44,48,44,48,44,48,44,48,44,48,
	44,48,44,48,93,44,34,109,97,99,114,111,78,97,109,101,115,34,58,91,34,34,44,34,
	34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,44,34,34,93,44,34,99,97,
	110,118,97,115,34,58,123,34,101,120,116,101,110,116,34,58,48,44,34,99,111,108,108,97,
	112,115,101,100,34,58,102,97,108,115,101,125,125,
};
} // namespace

TEST_CASE("fm lanes: a device this build lacks in a lane's patch reaches the editor's one load line, led by the lane's letter, once; the line joins the top-level report's with a bar, and a save's notes join it once, merged in order") {
	ParamBridge bridge;
	Head head(bridge);
	CHECK(bridge.takeLaneLoadNotes().empty()); // a clean rack notes nothing
	const std::vector<uint8_t> old(std::begin(kOldWavetablePatchBytes), std::end(kOldWavetablePatchBytes));
	REQUIRE(fr::kContainerOps.loadState(head.storage, old.data(), old.size()));
	const std::vector<std::string> notes = bridge.takeLaneLoadNotes();
	REQUIRE(notes.size() == 1);
	CHECK(notes[0] == "Lane A: Loaded with changes: 'wavetabl' is not a device this build has (kept in its place)");
	CHECK(bridge.takeLaneLoadNotes().empty()); // taken once
	// THE LINE THE EDITOR SAYS: the top-level report's, then each lane's, joined; either alone is itself.
	CHECK(ParamBridge::joinLoadLines("Loaded with changes: x", notes) == "Loaded with changes: x | " + notes[0]);
	CHECK(ParamBridge::joinLoadLines("", notes) == notes[0]);
	CHECK(ParamBridge::joinLoadLines("top", {}) == "top");
	CHECK(ParamBridge::joinLoadLines("", {}).empty());
	// THE CALL THE EDITOR'S FRAME MAKES: the lane's note with an empty report is the line, taken once; a report's own line comes first.
	REQUIRE(fr::kContainerOps.loadState(head.storage, old.data(), old.size()));
	const rack::LoadReport none;
	CHECK(bridge.takeLoadLine(none, "") == notes[0]);
	CHECK(bridge.takeLoadLine(none, "").empty());
	REQUIRE(fr::kContainerOps.loadState(head.storage, old.data(), old.size()));
	rack::LoadReport unknown;
	unknown.note(rack::LoadReport::Kind::DeviceUnknown, "patch", "fancyfx"); // the report has a line of its own
	const std::string line = bridge.takeLoadLine(unknown, "");
	CHECK(line.rfind("Loaded with changes: 'fancyfx' is not a device this build has (kept in its place) | ", 0) == 0);
	CHECK(line.size() > notes[0].size());
	CHECK(line.substr(line.size() - notes[0].size()) == notes[0]); // the lane's note ends it
	CHECK(line.find(" | ") != std::string::npos);
	// A SAVE'S NOTES: taken by the save walk (for the log) and said once through the same line; two saves before the editor looks merge, in order.
	rack::SaveNote a, b;
	a.name = "Alpha";
	a.kind = rack::SaveNote::Kind::KeptStored;
	b.name = "Beta";
	b.kind = rack::SaveNote::Kind::NoneStored;
	bridge.noteSaveForTest({ a });
	CHECK(bridge.takeSaveNotes().size() == 1); // the walk's own take is unchanged
	bridge.noteSaveForTest({ b });
	CHECK(bridge.takeSaveNotes().size() == 1);
	const std::string said = bridge.takeLoadLine(none, "");
	CHECK(said == rack::saveNoteLine(a) + " | " + rack::saveNoteLine(b));
	CHECK(said.rfind("Saved with changes: 'Alpha' could not save its state; its last stored state was kept", 0) == 0);
	CHECK(said.find("'Beta' could not save its state; nothing was stored for it, so it will come back empty") != std::string::npos);
	CHECK(bridge.takeLoadLine(none, "").empty()); // said once
}

TEST_CASE("synth: a macro the host writes shows on the bound Macros 8 knob in the synth's own strip, on the next frame and after the canvas is resized") {
	ModFixture f(true); // the synth as the product builds it: the bound Macros 8 in the strip
	ui::MacrosCard* card = f.macrosCard();
	REQUIRE(card != nullptr);
	(void)f.gui.tickForTest();
	CHECK(card->drawnValueForTest(0) == doctest::Approx(0.0f));
	// THE HOST WRITES macro 1 (the plugin's parameter 0 IS the bound Macros 8's first knob): through the parameter table the engine reads and the bridge publishes, as a host's write arrives.
	feathers::ParamSet params;
	params.setBase(static_cast<clap_id>(macroParam(0)), 1.0);
	f.bridge.publish(params);
	f.bridge.refresh();
	(void)f.gui.tickForTest();
	CHECK(card->drawnValueForTest(0) == doctest::Approx(1.0f)); // the value its knob was last drawn for
	CHECK(card->drawnValueForTest(1) == doctest::Approx(0.0f)); // and the others are untouched
	// A SECOND WRITE, and a resize of the canvas in between: the face follows both.
	params.setBase(static_cast<clap_id>(macroParam(0)), 0.25);
	f.bridge.publish(params);
	f.bridge.refresh();
	REQUIRE(f.gui.setSize(static_cast<uint32_t>(Gui::kLogicalWidth * f.scale) + 40, static_cast<uint32_t>(Gui::kLogicalHeight * f.scale) + 30));
	(void)f.gui.tickForTest();
	card = f.macrosCard();
	REQUIRE(card != nullptr);
	CHECK(card->drawnValueForTest(0) == doctest::Approx(0.25f));
}

TEST_CASE("fm card: a warp's Variation box stands in its cell only for the four warps that read one, says what it does for that warp, is a modulation target and not a stereo destination, and writes the slot's own key") {
	FmFixture f;
	f.kind(0, 1);
	size_t readers = 0;
	for (int type = 0; type < fs::kWarpTypeCount; ++type) {
		CAPTURE(type);
		CAPTURE(fs::kWarpTypes[type].name);
		f.head.setSource(0, fs::Param::Warp1Type, static_cast<double>(type));
		f.head.lane(0)->drain();
		feathers::ui::FmSourceCard* card = f.card(0);
		const bool reads = fs::warpVariationHelp(type) != nullptr && type != 0;
		feathers::ui::ValueBox* box = card->warpVariationForTest(0);
		REQUIRE(box != nullptr);
		CHECK(box->isVisible() == reads); // hidden, not greyed, where the warp has none
		CHECK(!card->stereoDestinationForTest(static_cast<size_t>(fs::Param::Warp1Var)));
		CHECK(card->warpVariationForTest(1)->isVisible() == false); // the other slot is Off
		if (!reads) {
			continue;
		}
		++readers;
		// IN THE CELL, between the menu and the Amount, over neither.
		visage::Frame* cell = card->warpCellForTest(0);
		CHECK(card->frameOfForTest(static_cast<size_t>(fs::Param::Warp1Var)) == cell);
		CHECK(card->warpBoxForTest(0)->bounds().right() <= box->x() + 0.5f);
		CHECK(box->bounds().right() <= card->warpAmountForTest(0)->x() + 0.5f);
		CHECK(box->x() + box->width() <= cell->width() + 0.5f);
		CHECK(box->width() >= 36.0f);
		CHECK(card->warpBoxForTest(0)->width() >= 60.0f); // the menu keeps room for the type's name
		// ITS TOOLTIP SAYS WHAT IT DOES FOR THIS WARP.
		CHECK(feathers::ui::hoverText(*box, { 5.0f, 5.0f }).find(fs::warpVariationHelp(type)) != std::string::npos);
		// A MODULATION TARGET: armed, the box would take the route.
		f.stage.laneModForTest(0).focus(feathers::ui::macroSourceAt(0));
		f.stage.laneModForTest(0).arm(true);
		CHECK(box->control().display().isDestination);
		CHECK(box->mappable(false));
		f.stage.laneModForTest(0).arm(false);
		// A DRAG UP writes the slot's variation key (0..1), the other slot's is untouched.
		const float x = box->width() * 0.5f;
		box->processMouseDown(at(x, 8.0f));
		box->processMouseDrag(at(x, 8.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		box->processMouseUp(at(x, 8.0f - feathers::ui::ValueBox::kDragRange * 0.3f));
		const float v = f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Warp1Var));
		CHECK(v > 0.0f);
		CHECK(v <= 1.0f);
		CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Warp2Var)) == 0.0f);
		f.head.setSource(0, fs::Param::Warp1Var, 0.0);
	}
	CHECK(readers == 4); // Sync window, Clip, Fold, Hard sync
}

TEST_CASE("fm card: the picture follows a warp's Variation: Fold bias, Clip knee, Sync window length and the Hard sync reset phase read as their definitions say, and Variation 0 is the plain warp") {
	FmFixture f;
	f.kind(0, 1);
	const auto rowOf = [](const char* name) {
		for (int i = 0; i < fs::kWarpTypeCount; ++i) {
			if (std::string(fs::kWarpTypes[i].name) == name) {
				return i;
			}
		}
		return -1;
	};
	constexpr int kPoints = 600;
	const auto wave = [&](int row, double amount, double variation) {
		f.head.setSource(0, fs::Param::Warp1Type, static_cast<double>(row));
		f.head.setSource(0, fs::Param::Warp1Amount, amount);
		f.head.setSource(0, fs::Param::Warp1Var, variation);
		f.head.lane(0)->drain();
		return f.card(0)->pictureForTest()->samplesForTest(kPoints);
	};
	const auto sine = [](double phase) { return std::sin(2.0 * kPi * phase); };
	const auto frac = [](double x) { return x - std::floor(x); };
	const auto cycle = [&](int i) { return frac(2.0 * i / kPoints); };
	// A RESTATEMENT AGAINST THE PICTURE, away from the cycle's ends.
	const auto matches = [&](const std::vector<float>& got, const auto& expected) {
		double worst = 0.0;
		for (int i = 4; i < kPoints - 4; ++i) {
			const double p = cycle(i);
			if (p < 0.005 || p > 0.995) {
				continue;
			}
			worst = std::max(worst, std::abs(static_cast<double>(got[static_cast<size_t>(i)]) - expected(p)));
		}
		return worst;
	};
	const double a = 0.6;
	// FOLD at amount a, bias v: the driven read (1 + 3a) offset by v before it folds (period 4).
	const int fold = rowOf("Fold");
	for (const double v : { 0.0, 0.5, 1.0 }) {
		CAPTURE(v);
		const auto expected = [&](double p) {
			double x = (2.0 * p - 1.0) * (1.0 + 3.0 * a) + 1.0 + v;
			x -= 4.0 * std::floor(x * 0.25);
			x = (x < 2.0 ? x : 4.0 - x) - 1.0;
			return sine(0.5 + 0.5 * x);
		};
		CHECK(matches(wave(fold, a, v), expected) < 6.0e-3);
	}
	CHECK(wave(fold, a, 0.0) != wave(fold, a, 1.0)); // not vacuous
	// CLIP at amount a, knee v: the soft stop of half-width v / 2.
	const int clip = rowOf("Clip");
	for (const double v : { 0.0, 0.5, 1.0 }) {
		CAPTURE(v);
		const auto expected = [&](double p) {
			const double k = 1.0 + 3.0 * a, k2 = 0.5 * v;
			const double x = (p - 0.5) * k, ax = std::abs(x);
			double y = std::min(ax, 0.5);
			if (k2 > 0.0) {
				const double t = std::min(std::max(ax - (0.5 - k2), 0.0), 2.0 * k2);
				y = std::min(ax - t * t / (4.0 * k2), 0.5);
			}
			return sine(0.5 + std::copysign(y, x));
		};
		CHECK(matches(wave(clip, a, v), expected) < 6.0e-3);
	}
	CHECK(wave(clip, a, 0.0) != wave(clip, a, 1.0));
	// SYNC WINDOW at amount a, length v: the read 1 + 7a times a period, faded over the last eighth (v = 0) to the whole cycle (v = 1).
	const int window = rowOf("Sync window");
	for (const double v : { 0.0, 0.5, 1.0 }) {
		CAPTURE(v);
		const auto expected = [&](double p) {
			const double q = p * (1.0 + 7.0 * a);
			const double fade = std::min(1.0, 8.0 * a);
			const double shape = std::min(1.0, (1.0 - p) * (v > 0.0 ? 8.0 - 7.0 * v : 8.0));
			return (1.0 - fade * (1.0 - shape)) * sine(frac(q));
		};
		CHECK(matches(wave(window, a, v), expected) < 6.0e-3);
	}
	CHECK(wave(window, a, 0.0) != wave(window, a, 1.0));
	// HARD SYNC at amount a, reset phase v: the read restarts at v / 2 of a cycle, 1 + 7a times faster.
	const int sync = rowOf("Hard sync");
	for (const double v : { 0.0, 0.5, 1.0 }) {
		CAPTURE(v);
		const auto expected = [&](double p) { return sine(frac((1.0 + 7.0 * a) * p + 0.5 * v)); };
		CHECK(matches(wave(sync, a, v), expected) < 6.0e-3);
	}
	CHECK(wave(sync, a, 0.0) != wave(sync, a, 1.0));
}

#include "fx/plugin/plugin_body.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/hosting_prefs.h"
#include "hosting/plugin_directory.h"
#include "plugin/ui/plugin_offer.h"

#include <fstream>
#include <unistd.h>

namespace {
/// A SCANNER THAT READS NO FILE: `fx.clap` holds an audio effect, `inst.clap` an instrument.
class EffectAndInstrumentScanner final : public feathers::hosting::FileScanner {
public:
	bool scan(const std::string& path, std::vector<feathers::hosting::PluginInfo>* out, std::string*) override {
		feathers::hosting::PluginInfo p;
		const bool instrument = path.find("inst.clap") != std::string::npos;
		p.id = instrument ? "test.fm.instrument" : "test.fm.effect";
		p.name = instrument ? "Fm Instrument" : "Fm Effect";
		p.vendor = "Maker";
		p.features = { instrument ? "instrument" : "audio-effect" };
		p.path = path;
		out->push_back(std::move(p));
		return true;
	}
};
} // namespace

TEST_CASE("fm stage: an FM lane's add menu offers a scanned effect plugin under Third Party and not a scanned instrument, and the pick adds a plugin device to that lane whose body names the effect") {
	feathers::hosting::setHostingEnabled(true);
	namespace sfs = std::filesystem;
	const sfs::path root = sfs::temp_directory_path() / ("feathers-fm-lane-offer-" + std::to_string(::getpid()));
	sfs::create_directories(root / "search");
	std::ofstream(root / "search" / "fx.clap") << "not a plugin";
	std::ofstream(root / "search" / "inst.clap") << "not a plugin";
	feathers::hosting::DirectoryPaths paths;
	paths.searchPaths = { root / "search" };
	paths.cacheFile = root / "cache" / "scan.cache";
	paths.sentinelFile = root / "cache" / "scan.sentinel";
	paths.blocklistFile = root / "config" / "blocklist.txt";
	feathers::hosting::PluginDirectory directory(paths, std::make_unique<EffectAndInstrumentScanner>());
	directory.load();
	directory.scan();
	feathers::hosting::setPluginDirectoryForTest(&directory);
	{
		REQUIRE(directory.offered(true).size() == 2); // not vacuous: a site with notes would be offered both
		FmFixture f;
		feathers::hosting::setHostingEnabled(true);
		f.stage.selectSlotForTest(0);
		f.stage.update();
		ChainColumn* column = f.stage.columnForTest(0);
		REQUIRE(column != nullptr);
		const size_t before = f.head.lane(0)->chainLength();
		const visage::PopupMenu menu = column->addMenuForTest();
		const auto offered = column->addable();
		// THE "Third Party" SECTION holds one row: the effect, by name; the instrument is not drawn.
		const auto section = std::find_if(menu.options().begin(), menu.options().end(),
		                                  [](const visage::PopupMenu& o) { return o.name().toUtf8() == "Third Party"; });
		REQUIRE(section != menu.options().end());
		std::vector<std::string> rows;
		const std::function<void(const visage::PopupMenu&)> walk = [&](const visage::PopupMenu& m) {
			for (const visage::PopupMenu& o : m.options()) {
				if (o.options().empty() && !o.isBreak()) {
					rows.push_back(o.name().toUtf8());
				}
				walk(o);
			}
		};
		walk(*section);
		CHECK(std::count_if(rows.begin(), rows.end(), [](const std::string& r) { return r.find("Fm Effect") != std::string::npos; }) == 1);
		CHECK(std::none_of(rows.begin(), rows.end(), [](const std::string& r) { return r.find("Fm Instrument") != std::string::npos; }));
		// THE PICK: the first plugin row, which is the effect.
		const feathers::ui::PluginOffer offer = feathers::ui::currentPluginOffer(false);
		REQUIRE(offer.plugins.size() == 1);
		menu.onSelection().callback(static_cast<int>(feathers::ui::pluginRowBase(offered.size())));
		f.head.lane(0)->drain();
		REQUIRE(f.head.lane(0)->chainLength() == before + 1);
		feathers::DeviceInstanceId made = kNoInstance;
		for (size_t i = 0; i < f.head.lane(0)->chainLength(); ++i) {
			const feathers::DeviceInstanceId id = f.head.lane(0)->deviceAtPosition(i);
			const feathers::device::Descriptor* d = f.head.lane(0)->descriptorOf(id);
			if (d != nullptr && feathers::device::sameTag(d->traits.tag, feathers::fx::plugin::kTraits.tag)) {
				made = id;
			}
		}
		REQUIRE(made != kNoInstance);
		const std::span<const uint8_t> bytes = f.head.lane(0)->containerBodyOf(made);
		feathers::fx::plugin::Body body;
		REQUIRE(feathers::fx::plugin::parseBody(bytes.data(), bytes.size(), &body));
		CHECK(body.id == "test.fm.effect");
	}
	feathers::hosting::setPluginDirectoryForTest(nullptr);
	feathers::hosting::setHostingEnabled(false);
	std::error_code ec;
	sfs::remove_all(root, ec);
}

#include "sampler_fixture.h"

TEST_CASE("fm card: a Sample oscillator loads a file on the card's road, names it on its line, says why it is silent when it is, and dirties the patch only for a file it took") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain(); // the instance is built: its storage holds the sample
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	REQUIRE(card->loadChipForTest() != nullptr);
	CHECK(card->loadChipForTest()->isVisible());
	CHECK(card->sampleLineForTest() == "No sample loaded.");
	// A FILE THAT IS NOT THERE: refused, and the line says so with the path handed over (until the next good load).
	CHECK_FALSE(card->loadSampleFile("/nonexistent/feathers-no-such.wav"));
	CHECK(card->sampleLineForTest() == std::string("Not loaded: ") + feathers::fx::sampler::reasonText(feathers::fx::sampler::LoadError::Missing) + " (/nonexistent/feathers-no-such.wav)");
	// THE FIXTURE FILE: taken, named.
	const std::string path = feathers::test::fixtureSamplePath();
	REQUIRE(card->loadSampleFile(path));
	(void)card->updateContent();
	CHECK(card->sampleLineForTest() == feathers::fx::sampler::displayName(path));
	const void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
	REQUIRE(storage != nullptr);
	CHECK(fs::hasSample(storage));
	CHECK(fs::sampleUnavailableReason(storage).empty());
	// IN EVERY OTHER KIND THE CHIP AND THE FILE'S CONTROLS ARE NOT DRAWN (the file is kept: user data).
	f.kind(0, 1);
	card = f.card(0);
	CHECK_FALSE(card->loadChipForTest()->isVisible());
	CHECK_FALSE(card->sampleStripForTest()->isVisible());
	CHECK(fs::hasSample(storage));
}

namespace {
/// EVERY ROW OF A WARP BOX'S MENU: its id and its text, submenus walked.
std::vector<std::pair<int, std::string>> warpRows(const visage::PopupMenu& m) {
	std::vector<std::pair<int, std::string>> out;
	for (const visage::PopupMenu& o : m.options()) {
		if (!o.options().empty()) {
			for (const auto& r : warpRows(o)) {
				out.emplace_back(r.first, o.name().toUtf8() + " / " + r.second);
			}
		}
		else if (!o.isBreak()) {
			out.emplace_back(o.id(), o.name().toUtf8());
		}
	}
	return out;
}
} // namespace

TEST_CASE("fm card: a Sample oscillator's warp menu is the routes alone, a VIEW of the same ids and labels a Basic oscillator's menu has, and a pick stores what the Basic one stores") {
	FmFixture f;
	f.kind(0, 1); // Basic Shapes in lane A, which hears B, C and D
	feathers::ui::FmSourceCard* card = f.card(0);
	const auto basic = warpRows(card->warpBoxForTest(0)->menu());
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	card = f.card(0);
	const auto sample = warpRows(card->warpBoxForTest(0)->menu());
	// THE SAMPLE'S ROWS ARE THE BASIC'S WITHOUT THE PHASE TYPES: every row identical, id and text, none renumbered.
	std::vector<std::pair<int, std::string>> expected;
	for (const auto& r : basic) {
		const int type = r.first / feathers::ui::FmWarpBox::kStride;
		if (type == 0 || fs::kWarpTypes[type].route != fs::WarpRoute::Phase) {
			expected.push_back(r);
		}
	}
	CHECK(sample == expected);
	CHECK(sample.size() < basic.size()); // not vacuous: phase types were offered to the Basic
	// A PICK OF PM FROM LANE C stores type 1 and input "Lane C", as on the Basic.
	const int pm = 1 * feathers::ui::FmWarpBox::kStride + fs::kWarpSourceLaneA + 2;
	REQUIRE(std::any_of(sample.begin(), sample.end(), [&](const auto& r) { return r.first == pm; }));
	card->warpBoxForTest(0)->pick(pm);
	f.head.lane(0)->drain();
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Warp1Type)) == 1.0f);
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::Warp1In)) == static_cast<float>(fs::kWarpSourceLaneA + 2));
}

TEST_CASE("fm card: on a Sample oscillator a warp drawn Off (none, or a stored phase warp) has its Amount and Variation hidden, not greyed; a route shows its Amount") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	const auto setType = [&](int type) {
		f.head.setSource(0, fs::Param::Warp1Type, type);
		f.stage.update();
	};
	setType(0);
	feathers::ui::FmSourceCard* card = f.card(0);
	CHECK(card->warpBoxForTest(0)->readout() == "Off");
	CHECK_FALSE(card->warpAmountForTest(0)->isVisible());
	setType(11); // Fold, a phase warp that reads a Variation: stored, inert on a Sample
	card = f.card(0);
	CHECK(card->warpBoxForTest(0)->readout() == "Off");
	CHECK_FALSE(card->warpAmountForTest(0)->isVisible());
	CHECK_FALSE(card->warpVariationForTest(0)->isVisible());
	setType(1); // PM: a route a Sample takes
	card = f.card(0);
	CHECK(card->warpBoxForTest(0)->readout() != "Off");
	CHECK(card->warpAmountForTest(0)->isVisible());
	// THE SAME STORED FOLD ON A BASIC SLOT IS A LIVE WARP, drawn by name with its Amount and Variation.
	setType(11);
	f.kind(0, 1);
	card = f.card(0);
	CHECK(card->warpBoxForTest(0)->readout() == "Fold");
	CHECK(card->warpAmountForTest(0)->isVisible());
	CHECK(card->warpVariationForTest(0)->isVisible());
}

TEST_CASE("fm warp box: a Sample oscillator's box is live where it has a lane to hear (A), and not in lane D or in the rack, where it has nothing to hear and no cycle to bend") {
	FmFixture f;
	feathers::ui::FmSourceCard* card = f.card(0);
	feathers::ui::FmWarpBox* box = card->warpBoxForTest(0);
	REQUIRE(box != nullptr);
	box->setPlace(0, true, false);
	CHECK(box->live());
	box->setPlace(3, true, false);
	CHECK_FALSE(box->live());
	box->setPlace(-1, true, false);
	CHECK_FALSE(box->live());
	// A BASIC SLOT IN THE SAME PLACES: lane D and the rack bend its own cycle, so they are live (not vacuous).
	box->setPlace(3, true, true);
	CHECK(box->live());
	box->setPlace(-1, true, true);
	CHECK(box->live());
}

namespace {
/// **WHETHER A SAMPLE FILE'S NAME IS ONE THE CARD SAYS IT TAKES** (its tooltips: "a WAV, AIFF or FLAC file"), restated as a plain compare of the
/// extension, in any case. Not by evaluating the frame's regex: std::regex under -fsanitize=address with g++-14 trips -Werror=maybe-uninitialized
/// inside libstdc++, and the sanitize gate builds this file. The frame's rule is tied to this one by name below (its regex IS kAudioDropRegex).
bool namesAudio(const std::string& path) {
	const size_t dot = path.find_last_of('.');
	if (dot == std::string::npos) {
		return false;
	}
	std::string ext = path.substr(dot + 1);
	for (char& c : ext) {
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	return ext == "wav" || ext == "aif" || ext == "aiff" || ext == "flac";
}

/// **THE FRAME A DROP OF `files` AT `point` (the card's coordinates) LANDS ON**, by visage's own rule restated (WindowEventHandler::dragDropFrame): the
/// frame under the point, or the nearest ancestor, that takes files, one unless it takes several, each file's name one it takes. Null for none.
visage::Frame* dropTargetAt(visage::Frame& top, visage::Point point, const std::vector<std::string>& files) {
	for (visage::Frame* f = top.frameAtPoint(point); f != nullptr; f = f->parent()) {
		if (!f->receivesDragDropFiles() || (files.size() > 1 && !f->receivesMultipleDragDropFiles())) {
			continue;
		}
		REQUIRE(f->dragDropFileExtensionRegex() == std::string(feathers::fx::sampler::kAudioDropRegex)); // the only rule this card's frames carry
		bool all = true;
		for (const std::string& path : files) {
			all = all && namesAudio(path);
		}
		if (all) {
			return f;
		}
	}
	return nullptr;
}
} // namespace

TEST_CASE("fm card: a FOLDED Sample oscillator's mini wave takes a dropped sample file by the line's rule and loads it (the folded card shows no line); a file that is not audio finds no target; the open card's line still takes one") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	const void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
	REQUIRE(storage != nullptr);
	const std::string path = feathers::test::fixtureSamplePath();
	card->setFolded(true);
	// AS A VERTICAL LANE LAYS A FOLDED CARD (a rack's column): full width, the mini wave under the head. (The FM stage's horizontal row folds a card to a
	// narrow strip, where the mini wave has no width; there the open card's line and plot take the drop.)
	card->setBounds(card->x(), card->y(), 300.0f, card->laneHeightAt(300.0f));
	feathers::ui::FmSamplePicture* mini = card->samplePictureForTest();
	REQUIRE(mini != nullptr);
	REQUIRE(mini->isVisible());
	REQUIRE(mini->width() > 100.0f);
	CHECK_FALSE(card->sampleLineFrameForTest()->isVisible()); // nothing else on the folded card to drop on
	const visage::Point onMini { mini->x() + 0.5f * mini->width(), mini->y() + 0.5f * mini->height() };
	// NOT AUDIO: no frame on the folded card takes it.
	CHECK(dropTargetAt(*card, onMini, { "/tmp/notes.txt" }) == nullptr);
	// AUDIO: the mini wave takes it, and it loads by the card's own road.
	visage::Frame* target = dropTargetAt(*card, onMini, { path });
	CHECK(target == mini);
	REQUIRE(target != nullptr);
	CHECK_FALSE(fs::hasSample(storage));
	target->dropFiles({ path });
	(void)card->updateContent();
	CHECK(fs::hasSample(storage));
	CHECK(card->sampleLineForTest() == feathers::fx::sampler::displayName(path)); // the value: the slot's sample is the file
	// AND OPEN, THE LINE STILL TAKES ONE (by the same rule, the same road).
	card->setFolded(false);
	feathers::ui::FmSampleLine* line = card->sampleLineFrameForTest();
	REQUIRE(line->isVisible());
	const visage::Point onLine { line->x() + 0.5f * line->width(), line->y() + 0.5f * line->height() };
	CHECK(dropTargetAt(*card, onLine, { path }) == card->sampleStripForTest()); // the name is drawn over the plot and passes the mouse to it: the plot takes the drop
	CHECK(dropTargetAt(*card, onLine, { "/tmp/notes.txt" }) == nullptr);
}

namespace {

/// A SAMPLE OSCILLATOR'S CARD with a file loaded and adopted (the drain's own step), and the two pictures' repaint counts to compare against.
struct SamplePictureRig {
	FmFixture f;
	feathers::ui::FmSourceCard* card = nullptr;
	void* storage = nullptr;
	SamplePictureRig() {
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.lane(0)->drain();
		f.stage.update();
		card = f.card(0);
		storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
		REQUIRE(storage != nullptr);
	}
	/// Load `path` and settle: the audio thread's adoption, then the card's beat. Returns whether the slot took it.
	bool load(const std::string& path) {
		const bool taken = card->loadSampleFile(path);
		fs::adoptSample(storage);
		(void)card->updateContent();
		return taken;
	}
	static std::string fileIn(const std::string& dirName, const std::string& name, double turns) {
		const std::string dir = std::filesystem::temp_directory_path().string() + "/" + dirName;
		std::filesystem::create_directories(dir);
		std::vector<float> samples(4800);
		for (size_t i = 0; i < samples.size(); ++i) {
			samples[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * turns * static_cast<double>(i) / static_cast<double>(samples.size())));
		}
		writeWav(dir + "/" + name, samples);
		return dir + "/" + name;
	}
};

} // namespace

TEST_CASE("fm card: a sample swapped for another file of the SAME name leaves the line as it was and still repaints the mini wave and the strip; a swap to a different name repaints both too; nothing moved repaints nothing") {
	SamplePictureRig r;
	const std::string a = SamplePictureRig::fileIn("fm_redraw_a", "same.wav", 3.0);
	const std::string b = SamplePictureRig::fileIn("fm_redraw_b", "same.wav", 11.0);
	const std::string c = SamplePictureRig::fileIn("fm_redraw_c", "other.wav", 5.0);
	REQUIRE(r.load(a));
	const std::string line = r.card->sampleLineForTest();
	const uint64_t serialA = r.card->drawnSampleSerialForTest();
	REQUIRE(serialA != 0);
	// NOTHING MOVED: a beat repaints nothing.
	size_t strip = r.card->sampleStripToldForTest();
	size_t mini = r.card->samplePictureToldForTest();
	(void)r.card->updateContent();
	CHECK(r.card->sampleStripToldForTest() == strip);
	CHECK(r.card->samplePictureToldForTest() == mini);
	// THE SAME NAME FROM ANOTHER FOLDER: the line is the same words, the serial is not, and both pictures are told.
	REQUIRE(r.load(b));
	CHECK(r.card->sampleLineForTest() == line);
	CHECK(r.card->drawnSampleSerialForTest() != serialA);
	CHECK(r.card->sampleStripToldForTest() == strip + 1);
	CHECK(r.card->samplePictureToldForTest() == mini + 1);
	// A DIFFERENT NAME: the line changes, and the strip is told too (it was only the mini wave before).
	strip = r.card->sampleStripToldForTest();
	mini = r.card->samplePictureToldForTest();
	REQUIRE(r.load(c));
	CHECK(r.card->sampleLineForTest() != line);
	CHECK(r.card->sampleStripToldForTest() > strip); // the load's own beat (the new line), then the adoption's (the new serial)
	CHECK(r.card->samplePictureToldForTest() > mini);
	// CLEARED: serial 0, and both are told.
	strip = r.card->sampleStripToldForTest();
	fs::clearSample(r.storage);
	fs::adoptSample(r.storage);
	(void)r.card->updateContent();
	CHECK(r.card->drawnSampleSerialForTest() == 0);
	CHECK(r.card->sampleStripToldForTest() == strip + 1);
}

TEST_CASE("fm card: a FOLDED Sample oscillator's mini wave repaints when the sample is swapped for another file of the same name") {
	SamplePictureRig r;
	const std::string a = SamplePictureRig::fileIn("fm_redraw_fold_a", "same.wav", 3.0);
	const std::string b = SamplePictureRig::fileIn("fm_redraw_fold_b", "same.wav", 11.0);
	REQUIRE(r.load(a));
	r.card->setFolded(true);
	r.card->setBounds(r.card->x(), r.card->y(), 300.0f, r.card->laneHeightAt(300.0f));
	REQUIRE(r.card->samplePictureForTest()->isVisible());
	const std::string line = r.card->sampleLineForTest();
	const size_t mini = r.card->samplePictureToldForTest();
	REQUIRE(r.load(b));
	CHECK(r.card->sampleLineForTest() == line);
	CHECK(r.card->samplePictureToldForTest() == mini + 1);
}

TEST_CASE("fm card: the Sample's Play style greys what it does not use, with a reason, and hides nothing: Key Follow only in Keyed, the pitch cells (Octave, Semitones, ratio, Coarse, Fine) and the stack (Stack, Detune, Spread) only not in Raw") {
	SamplePictureRig r;
	const std::string a = SamplePictureRig::fileIn("fm_style_a", "style.wav", 3.0);
	REQUIRE(r.load(a));
	feathers::ui::SegmentedControl* style = r.card->sampleStyleForTest();
	REQUIRE(style != nullptr);
	CHECK(style->isVisible());
	feathers::ui::ValueBox* key = r.card->sampleValueBoxForTest(fs::Param::SampleKeyFollow);
	REQUIRE(key != nullptr);
	const auto pitchCells = [&] {
		std::vector<feathers::ui::ValueBox*> out;
		for (size_t i = 0; i < 4; ++i) {
			out.push_back(r.card->pitchBoxForTest(i));
		}
		for (size_t i = 0; i < 2; ++i) {
			out.push_back(r.card->ratioBoxForTest(i));
		}
		return out;
	};
	const auto setStyle = [&](double v) {
		r.f.head.setSource(0, fs::Param::SamplePlayStyle, v);
		(void)r.card->updateContent();
		CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SamplePlayStyle)) == v); // the control is the row's: an index into Keyed, Fixed, Raw
	};
	const auto stackBoxes = [&] {
		std::vector<feathers::ui::ValueBox*> out;
		for (size_t i = 0; i < 3; ++i) {
			out.push_back(r.card->stackBoxForTest(i));
			REQUIRE(out.back() != nullptr);
		}
		return out;
	};
	setStyle(0.0); // KEYED: everything live
	CHECK(key->enabled());
	for (feathers::ui::ValueBox* b : stackBoxes()) {
		CHECK(b->enabled());
		CHECK(b->isVisible());
	}
	for (feathers::ui::ValueBox* b : pitchCells()) {
		REQUIRE(b != nullptr);
		CHECK(b->enabled());
	}
	setStyle(1.0); // FIXED: Key Follow has nothing to follow; the pitch cells and the stack still move it
	for (feathers::ui::ValueBox* b : stackBoxes()) {
		CHECK(b->enabled());
	}
	CHECK_FALSE(key->enabled());
	CHECK(key->isVisible()); // greyed, not hidden
	for (feathers::ui::ValueBox* b : pitchCells()) {
		CHECK(b->enabled());
	}
	setStyle(2.0); // RAW: no pitch at all, and one part: the whole stack greys, whatever is stored
	for (feathers::ui::ValueBox* b : stackBoxes()) {
		CHECK_FALSE(b->enabled());
		CHECK(b->isVisible());
		REQUIRE(b->disabledReason() != nullptr);
		CHECK(std::string(b->disabledReason()).find("Raw plays the file as it is") == 0);
	}
	CHECK_FALSE(key->enabled());
	CHECK(key->isVisible());
	for (feathers::ui::ValueBox* b : pitchCells()) {
		CHECK_FALSE(b->enabled());
		CHECK(b->isVisible());
	}
	setStyle(0.0); // and back
	CHECK(key->enabled());
	for (feathers::ui::ValueBox* b : pitchCells()) {
		CHECK(b->enabled());
	}
}

TEST_CASE("fm card: a long sample file name is cut from its start, so its extension and last digits stay readable, at 1x and 1.75x, and the tooltip keeps the whole name") {
	SamplePictureRig r;
	const std::string path = SamplePictureRig::fileIn("fm_longname", "feathers-fixture-sample-with-a-very-long-name-1091581.wav", 3.0);
	REQUIRE(r.load(path));
	feathers::ui::FmSampleLine* line = r.card->sampleLineFrameForTest();
	REQUIRE(line != nullptr);
	const std::string whole = feathers::fx::sampler::displayName(path);
	REQUIRE(line->line() == whole);
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
	visage::Frame* home = line->parent();
	editor.addChild(line);
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		editor.setDpiScale(scale);
		line->setBounds(10.0f, 10.0f, 120.0f, 18.0f);
		const std::string shown = line->shownForTest();
		CHECK(shown.rfind("...", 0) == 0);
		CHECK(shown.size() < whole.size());
		CHECK(shown.size() > 3);
		CHECK(shown.substr(shown.size() - 12) == whole.substr(whole.size() - 12)); // the end, with ".wav", is the end
		CHECK(feathers::ui::textWidth(shown, feathers::ui::font(feathers::ui::kKnobReadoutSize)) <= line->width() - 8.0f);
		CHECK(std::string(line->tooltipAt({ 1.0f, 1.0f })) == whole);
		line->setBounds(10.0f, 10.0f, 400.0f, 18.0f); // room enough: shown whole
		CHECK(line->shownForTest() == whole);
	}
	if (home != nullptr) {
		home->addChild(line);
	}
}

TEST_CASE("fm card: in the rack the Sample's pitch cells and its play style beside Kind hold their values unclipped at the longest values, in every style, at 1x and 1.75x, and the card stays inside the unit's 336") {
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	visage::Frame* home = card->parent();
	editor.addChild(card);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
	// THE LONGEST VALUES OF THE PITCH CELLS: the widest numbers and signs each box can print.
	f.head.setSource(0, fs::Param::PitchOct, -2.0);
	f.head.setSource(0, fs::Param::PitchSemi, -11.0);
	f.head.setSource(0, fs::Param::Coarse, -48.0);
	f.head.setSource(0, fs::Param::Fine, -100.0);
	f.head.setSource(0, fs::Param::RatioNum, 16.0);
	f.head.setSource(0, fs::Param::RatioDen, 16.0);
	f.head.setSource(0, fs::Param::StackCount, 8.0);
	f.head.setSource(0, fs::Param::StackDetune, 50.0);
	f.head.setSource(0, fs::Param::StackSpread, 1.0);
	for (const float scale : { 1.0f, 1.75f }) {
		editor.setDpiScale(scale);
		for (const double style : { 0.0, 1.0, 2.0 }) {
			CAPTURE(scale);
			CAPTURE(style);
			f.head.setSource(0, fs::Param::SamplePlayStyle, style);
			card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
			card->resized();
			(void)card->updateContent();
			CHECK(card->laneHeightAt(card->width()) <= feathers::ui::kCardUnitHeight);
			for (size_t i = 0; i < 4; ++i) {
				feathers::ui::ValueBox* box = card->pitchBoxForTest(i);
				REQUIRE(box != nullptr);
				CAPTURE(i);
				const std::string fault = layout_check::textFault(*box);
				CHECK_MESSAGE(fault.empty(), "a pitch box's text is cut: " << fault << " in a box " << box->width() << " wide");
				CHECK(std::abs(static_cast<float>(box->nativeWidth()) - scale * box->width()) <= 1.0f); // native width, as a scale change leaves it
			}
			for (size_t i = 0; i < 2; ++i) {
				feathers::ui::ValueBox* box = card->ratioBoxForTest(i);
				REQUIRE(box != nullptr);
				CHECK(layout_check::textFault(*box).empty());
			}
			// THE STACK ROW (Stack, Detune 10.00, Spread) at its longest values: each box's text whole, and the three in the card.
			for (const fs::Param sp : { fs::Param::StackCount, fs::Param::StackDetune, fs::Param::StackSpread }) {
				visage::Frame* box = card->widgetForTest(sp);
				REQUIRE(box != nullptr);
				CHECK(box->isVisible());
				CHECK(box->bounds().bottom() <= feathers::ui::kCardUnitHeight + 0.01f);
			}
			{
				const visage::Frame* cell = card->widgetForTest(fs::Param::StackCount); // the joined cell
				REQUIRE(cell != nullptr);
				CHECK(layout_check::textFault(*cell).empty());
			}
			feathers::ui::SegmentedControl* seg = card->sampleStyleForTest();
			REQUIRE(seg != nullptr);
			CHECK(seg->isVisible());
			CHECK(layout_check::textFault(*seg).empty());
			// THE PLAY STYLE STANDS BESIDE KIND, on the Kind row between it and Load, and each shows what it says unclipped (the Kind box reads "Sample").
			visage::Frame* kindBox = card->widgetForTest(fs::Param::Kind);
			REQUIRE(kindBox != nullptr);
			CHECK(seg->y() == doctest::Approx(kindBox->y()));
			CHECK(seg->x() >= kindBox->right());
			CHECK(card->loadChipForTest()->y() > seg->bottom()); // Load stands on the name line, under the Kind row
			CHECK(layout_check::textFault(*kindBox).empty());
			CHECK(seg->labelsFit());
		}
	}
	home->addChild(card);
}

TEST_CASE("fm card: the file's name and Load are drawn over the plot in the rack and pass the mouse to it: a marker under either is still the plot's, and a long name keeps its end, at 1x and 1.75x") {
	SamplePictureRig r;
	const std::string path = SamplePictureRig::fileIn("fm_overlay", "feathers-fixture-sample-with-a-very-long-name-1091581.wav", 3.0);
	REQUIRE(r.load(path));
	feathers::ui::FmSourceCard* card = r.card;
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
	visage::Frame* home = card->parent();
	editor.addChild(card);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
	r.f.head.setSource(0, fs::Param::SampleStart, 0.0);
	r.f.head.setSource(0, fs::Param::SampleEnd, 1.0);
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		editor.setDpiScale(scale);
		card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		card->resized();
		(void)card->updateContent();
		CHECK(card->laneHeightAt(card->width()) <= feathers::ui::kCardUnitHeight);
		feathers::ui::SampleStrip* strip = card->sampleStripForTest();
		feathers::ui::FmSampleLine* line = card->sampleLineFrameForTest();
		feathers::ui::FmSampleChip* chip = card->loadChipForTest();
		REQUIRE((strip != nullptr && line != nullptr && chip != nullptr));
		// OVER THE PLOT: both inside it, the name left of Load.
		CHECK(line->x() >= strip->x());
		CHECK(chip->right() <= strip->right() + 0.01f);
		CHECK(line->bottom() <= strip->bottom());
		CHECK(chip->bottom() <= strip->bottom());
		CHECK(line->right() <= chip->x() + 0.01f);
		// A LONG NAME KEEPS ITS END: cut from the start, the extension and the last digits whole, and the text inside the frame.
		const std::string whole = feathers::fx::sampler::displayName(path);
		const std::string shown = line->shownForTest();
		CHECK(shown.rfind("...", 0) == 0);
		CHECK(shown.substr(shown.size() - 12) == whole.substr(whole.size() - 12));
		CHECK(feathers::ui::textWidth(shown, feathers::ui::font(feathers::ui::kKnobReadoutSize)) <= line->width() - 8.0f);
		CHECK(std::abs(static_cast<float>(line->nativeWidth()) - scale * line->width()) <= 1.0f);
		// THE MARKERS UNDER THEM: End at the plot's right edge sits under Load, Start at its left under the name. The hit goes to the plot (the overlays ignore the mouse), which catches the marker by x.
		struct Under {
			int marker;
			double fraction;
			const visage::Frame* over;
		};
		for (const Under u : { Under { 1, 1.0, chip }, Under { 0, 0.0, line } }) {
			CAPTURE(u.marker);
			const float x = strip->xOf(u.fraction);
			const visage::Point inCard { strip->x() + x, u.over->y() + 0.5f * u.over->height() };
			CHECK(u.over->x() <= inCard.x);
			CHECK(inCard.x <= u.over->right());
			CHECK(card->frameAtPoint(inCard) == strip);
			CHECK(strip->markerAt(x) == u.marker);
			// AND IT MOVES: dragged to the middle, its control follows.
			strip->dragForTest(u.marker, x, strip->xOf(0.5));
			const fs::Param moved = u.marker == 0 ? fs::Param::SampleStart : fs::Param::SampleEnd;
			CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(moved)) == doctest::Approx(0.5).epsilon(0.02));
			r.f.head.setSource(0, moved, u.fraction);
		}
	}
	home->addChild(card);
}

TEST_CASE("fm card: a Start handle at the plot's left edge and an End handle at its right edge are drawn OVER the file's name and Load (a handle's line is the accent colour through them), and End cannot be dragged before Start nor Start past End") {
	visage::ApplicationEditor editor;
	const float w = 320.0f, h = 400.0f;
	editor.setBounds(0.0f, 0.0f, w, h);
	editor.setWindowless(static_cast<int>(w), static_cast<int>(h));
	if (!visage::Renderer::instance().supported()) {
		MESSAGE("SKIP no renderer");
		return;
	}
	editor.onDraw() = [&editor](visage::Canvas& canvas) {
		canvas.setColor(ui::kVoid);
		canvas.fill(0.0f, 0.0f, editor.width(), editor.height());
	};
	SamplePictureRig r;
	REQUIRE(r.load(SamplePictureRig::fileIn("fm_handles", "handles-under-name.wav", 3.0)));
	feathers::ui::FmSourceCard* card = r.card;
	visage::Frame* home = card->parent();
	editor.addChild(card);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
	card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
	card->resized();
	r.f.head.setSource(0, fs::Param::SampleStart, 0.0);
	r.f.head.setSource(0, fs::Param::SampleEnd, 1.0);
	(void)card->updateContent();
	feathers::ui::SampleStrip* strip = card->sampleStripForTest();
	feathers::ui::FmSampleLine* line = card->sampleLineFrameForTest();
	feathers::ui::FmSampleChip* chip = card->loadChipForTest();
	REQUIRE((strip != nullptr && line != nullptr && chip != nullptr));
	for (int i = 0; i < 6; ++i) {
		editor.redrawAll();
		editor.drawWindow();
	}
	// BY ORDER: the plot paints the wave, then the name and Load, then the markers; the two frames paint nothing of their own.
	CHECK(strip->paintOrderForTest() == "wom");
	// BY VALUE: the pixel on each handle's line, inside the name's and Load's backing, is the accent colour.
	const visage::Screenshot& shot = editor.takeScreenshot();
	const auto accentOnLine = [&](float x, const visage::Frame& under) {
		// the card's frame is at (10, 10) in the editor, the plot inside it. THE LINE IS ABOUT A PIXEL WIDE, so it lands on two pixels at part strength: a marker pixel is one that is bright and pinker than grey
		// (the accent's red and blue stand above its green), which neither the dark backing nor the name's grey text is.
		const float px = card->x() + strip->x() + x;
		const float py = card->y() + under.y() + 0.5f * under.height();
		for (int dx = -1; dx <= 1; ++dx) {
			const visage::Color c = shot.sample(static_cast<int>(px) + dx, static_cast<int>(py));
			const int r = static_cast<int>(c.hexRed()), g = static_cast<int>(c.hexGreen()), b = static_cast<int>(c.hexBlue());
			if (std::min(r, b) >= 100 && std::min(r, b) - g >= 25) {
				return true;
			}
		}
		return false;
	};
	CHECK(accentOnLine(strip->xOf(0.0), *line)); // Start, at the left edge, under the name
	CHECK(accentOnLine(strip->xOf(1.0), *chip)); // End, at the right edge, under Load
	// END STAYS AFTER START UNDER THE HAND: dragged to the far left it stops a minimum span past Start; Start dragged to the far right stops short of End.
	r.f.head.setSource(0, fs::Param::SampleStart, 0.3);
	r.f.head.setSource(0, fs::Param::SampleEnd, 0.8);
	strip->dragForTest(1, strip->xOf(0.8), strip->xOf(0.0));
	CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd)) == doctest::Approx(0.3 + feathers::ui::SampleStrip::kMinSpan).epsilon(1e-6));
	r.f.head.setSource(0, fs::Param::SampleStart, 0.3);
	r.f.head.setSource(0, fs::Param::SampleEnd, 0.8);
	strip->dragForTest(0, strip->xOf(0.3), strip->xOf(1.0));
	CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SampleStart)) == doctest::Approx(0.8 - feathers::ui::SampleStrip::kMinSpan).epsilon(1e-6));
	// AND A DRAG THAT KEEPS THE ORDER IS UNTOUCHED.
	r.f.head.setSource(0, fs::Param::SampleStart, 0.3);
	r.f.head.setSource(0, fs::Param::SampleEnd, 0.8);
	strip->dragForTest(1, strip->xOf(0.8), strip->xOf(0.6));
	CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd)) == doctest::Approx(0.6).epsilon(0.01));
	home->addChild(card);
}

TEST_CASE("fm card: the plot is repainted for its name and Load only when the name or Load changed, not on every tick") {
	SamplePictureRig r;
	(void)r.card->updateContent();
	const size_t base = r.card->sampleOverlayToldForTest();
	for (int tick = 0; tick < 50; ++tick) {
		(void)r.card->updateContent(); // nothing moved: the line says "No sample loaded." again
	}
	CHECK(r.card->sampleOverlayToldForTest() == base);
	// A NEW FILE MOVES THE LINE: told once, and not again by the ticks after.
	REQUIRE(r.load(SamplePictureRig::fileIn("fm_overlay_told", "told.wav", 3.0)));
	const size_t afterLoad = r.card->sampleOverlayToldForTest();
	CHECK(afterLoad > base);
	for (int tick = 0; tick < 50; ++tick) {
		(void)r.card->updateContent();
	}
	CHECK(r.card->sampleOverlayToldForTest() == afterLoad);
}

TEST_CASE("fm card: every plot handle and the plot itself answer a real click and drag through the window, at 1x and 1.75x: Start, End and the two loop handles go where the hand takes them, one after another, none stuck, and End and Start never cross") {
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		visage::ApplicationEditor editor;
		editor.setDpiScale(scale);
		editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
		SamplePictureRig r;
		REQUIRE(r.load(SamplePictureRig::fileIn("fm_realclick", "real-click.wav", 3.0)));
		feathers::ui::FmSourceCard* card = r.card;
		visage::Frame* home = card->parent();
		editor.addChild(card);
		card->setPlace(-1, feathers::ui::FmLaneSends {});
		card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
		card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		card->resized();
		r.f.head.setSource(0, fs::Param::SampleStart, 0.2);
		r.f.head.setSource(0, fs::Param::SampleEnd, 0.8);
		r.f.head.setSource(0, fs::Param::SampleLoop, 1.0);
		r.f.head.setSource(0, fs::Param::SampleLoopStart, 0.25);
		r.f.head.setSource(0, fs::Param::SampleLoopEnd, 0.75);
		(void)card->updateContent();
		feathers::ui::SampleStrip* strip = card->sampleStripForTest();
		REQUIRE(strip != nullptr);
		const auto value = [&](fs::Param p) { return static_cast<double>(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(p))); };
		const auto windowPoint = [&](float x) {
			const visage::Point origin = strip->positionInWindow();
			return visage::Point { origin.x + x, origin.y + 0.5f * strip->height() };
		};
		const auto drag = [&](double fromFraction, double toFraction) {
			dragThroughRoot(&editor, windowPoint(strip->xOf(fromFraction)), windowPoint(strip->xOf(toFraction)));
		};
		// START, then END, one after another (the plot is the target at each place: nothing over it takes the press).
		drag(0.2, 0.4);
		CHECK(value(fs::Param::SampleStart) == doctest::Approx(0.4).epsilon(0.01));
		drag(0.8, 0.6);
		CHECK(value(fs::Param::SampleEnd) == doctest::Approx(0.6).epsilon(0.01));
		// THE LOOP'S HANDLES are shares of Start .. End: at fraction f the share is (f - Start) / (End - Start).
		const double s = value(fs::Param::SampleStart), e = value(fs::Param::SampleEnd);
		const double ls = value(fs::Param::SampleLoopStart), le = value(fs::Param::SampleLoopEnd);
		drag(s + ls * (e - s), s + 0.4 * (e - s));
		CHECK(value(fs::Param::SampleLoopStart) == doctest::Approx(0.4).epsilon(0.02));
		drag(s + le * (e - s), s + 0.9 * (e - s));
		CHECK(value(fs::Param::SampleLoopEnd) == doctest::Approx(0.9).epsilon(0.02));
		// NEITHER CROSSES THE OTHER: End taken across Start stops a minimum span past it, and Start across End a span short of it; each can be taken back afterwards.
		drag(e, 0.05);
		CHECK(value(fs::Param::SampleEnd) == doctest::Approx(value(fs::Param::SampleStart) + feathers::ui::SampleStrip::kMinSpan).epsilon(1e-6));
		const double e2 = value(fs::Param::SampleEnd);
		drag(e2, 0.7);
		CHECK(value(fs::Param::SampleEnd) == doctest::Approx(0.7).epsilon(0.01)); // not stuck
		drag(value(fs::Param::SampleStart), 0.95);
		CHECK(value(fs::Param::SampleStart) == doctest::Approx(value(fs::Param::SampleEnd) - feathers::ui::SampleStrip::kMinSpan).epsilon(1e-6));
		home->addChild(card);
	}
}

namespace {

/// A SAMPLE CARD IN THE RACK'S PLACE, a file loaded, Start .. End and the loop's markers set, ready to be read through its plot.
struct MarkerRig {
	visage::ApplicationEditor editor;
	SamplePictureRig r;
	feathers::ui::FmSourceCard* card = nullptr;
	feathers::ui::SampleStrip* strip = nullptr;
	explicit MarkerRig(const char* name, double start = 0.2, double end = 0.8) {
		editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
		REQUIRE(r.load(SamplePictureRig::fileIn("fm_markers", name, 3.0)));
		r.f.head.setSource(0, fs::Param::SampleStart, start);
		r.f.head.setSource(0, fs::Param::SampleEnd, end);
		r.f.head.setSource(0, fs::Param::SampleLoop, 1.0);
		r.f.head.setSource(0, fs::Param::SampleLoopStart, 0.25); // shares of Start .. End, off both ends so no loop marker stands on Start or End
		r.f.head.setSource(0, fs::Param::SampleLoopEnd, 0.75);
		refit();
	}
	void refit() {
		card = r.f.card(0);
		if (card->parent() != &editor) {
			editor.addChild(card);
			card->setPlace(-1, feathers::ui::FmLaneSends {});
			card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
		}
		card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		card->resized();
		(void)card->updateContent();
		strip = card->sampleStripForTest();
		REQUIRE(strip != nullptr);
	}
	~MarkerRig() {
		if (card != nullptr && r.card != nullptr && card->parent() == &editor) {
			editor.removeChild(card);
		}
	}
};

} // namespace

TEST_CASE("fm card: with a source armed a press on a plot marker sets that marker's amount, not its value, and no other marker's; unarmed, the same press sets the value again") {
	MarkerRig m("armed.wav");
	FmFixture& f = m.r.f;
	fr::kContainerOps.setOuterGate(f.head.storage, ParamBridge::outerGateOver(&f.bridge, f.head.id));
	f.stage.update();
	const DeviceInstanceId lfo = f.bridge.rackDeviceAt(f.bridge.addRackDevice("LFO"));
	REQUIRE(lfo != kNoInstance);
	const device::Source source = device::Source::output(lfo, 0);
	m.refit();
	CHECK_FALSE(m.strip->modPlanForTest(1).halo);
	f.mod.focus(source);
	f.mod.arm(true);
	m.refit();
	CHECK(m.strip->modPlanForTest(1).halo); // the End marker is a destination while a source is armed
	const float x = m.strip->xOf(0.8); // End
	m.strip->processMouseDown(at(x, 40.0f));
	// THE AMOUNT DRAG RUNS ALONG THE MARKER'S OWN AXIS (x on the plot): toward the higher values raises it.
	m.strip->processMouseDrag(at(x + Knob::kRouteDragRange * 0.25f, 40.0f));
	m.strip->processMouseUp(at(x + Knob::kRouteDragRange * 0.25f, 40.0f));
	f.head.lane(0)->drain();
	const auto amountOf = [&](fs::Param p) { return f.head.lane(0)->routeAmount(source.asOuter(), device::Destination::control(f.head.source(0), static_cast<size_t>(p))); };
	CHECK(std::abs(amountOf(fs::Param::SampleEnd) - 0.65f) < 1.0e-4f); // the knob's seed, 0.4, and a quarter of its travel up
	for (const fs::Param other : { fs::Param::SampleStart, fs::Param::SampleLoopStart, fs::Param::SampleLoopEnd }) {
		CHECK(amountOf(other) == 0.0f);
	}
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd)) == doctest::Approx(0.8)); // the value did not move
	f.mod.arm(false);
	m.refit();
	// UNARMED, THE SAME PRESS ON ANOTHER PLACE SETS THE VALUE: dragged to 0.6 End goes there, and its amount stays.
	m.strip->dragForTest(1, x, m.strip->xOf(0.6));
	CHECK(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd)) == doctest::Approx(0.6).epsilon(0.01));
	CHECK(std::abs(amountOf(fs::Param::SampleEnd) - 0.65f) < 1.0e-4f);
}

TEST_CASE("fm card: a modulated plot marker stays at its value, its dot stands at the modulated place and its stroke runs from one to the other, in the plot's own x") {
	MarkerRig m("modulated.wav", 0.1, 0.3);
	FmFixture& f = m.r.f;
	rack::InnerChain* lane = fr::laneOf(f.head.storage, 0);
	lane->prepare(48000.0, 512);
	const auto end = device::Destination::control(f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd));
	lane->bridge()->setRouteAmount(device::Source::core(0), end, 0.5f);
	lane->engine().setMacro(0, 1.0f);
	std::vector<float> l(512), r(512);
	for (int i = 0; i < 4; ++i) {
		lane->process(l.data(), r.data(), 512);
	}
	CHECK(m.strip->refresh()); // the modulation alone asks for a repaint
	CHECK_FALSE(m.strip->refresh());
	const feathers::ui::ModHandlePlan plan = m.strip->modPlanForTest(1);
	REQUIRE(plan.axes.size() == 1);
	const feathers::ui::ModAxisPlan& a = plan.axes.front();
	REQUIRE(a.hasDot);
	REQUIRE(a.hasStroke);
	// BASE 0.3, SOURCE 1 AT AMOUNT 0.5 OVER THE CONTROL'S SPAN OF 1: the modulated End is 0.8.
	CHECK(std::abs(a.dot - m.strip->xOf(0.8)) < 0.05f);
	CHECK(std::abs(a.base - m.strip->xOf(0.3)) < 0.05f);
	CHECK(std::abs(a.strokeLo - m.strip->xOf(0.3)) < 0.05f);
	CHECK(std::abs(a.strokeHi - m.strip->xOf(0.8)) < 0.05f);
	CHECK_FALSE(m.strip->modPlanForTest(0).axes.front().hasDot); // Start is not modulated
}

namespace {

/// THE VALUE A CONTROL HOLDS NOW, read from the lane (not through the widget under test).
double fieldNow(MarkerRig& m, fs::Param p) { return static_cast<double>(m.r.f.head.lane(0)->fieldAt(m.r.f.head.source(0), static_cast<size_t>(p))); }

visage::MouseEvent clicks(float x, float y, int count) {
	visage::MouseEvent e = at(x, y);
	e.repeat_click_count = count;
	return e;
}

} // namespace

TEST_CASE("fm card: where End and Loop End stand on one another a press takes End, and Start before a Loop Start on it") {
	MarkerRig m("tie.wav");
	m.r.f.head.setSource(0, fs::Param::SampleLoopStart, 0.0); // the loop's defaults: the whole region
	m.r.f.head.setSource(0, fs::Param::SampleLoopEnd, 1.0);
	m.refit();
	CHECK(m.strip->markerFraction(3) == doctest::Approx(m.strip->markerFraction(1))); // the two stand together
	CHECK(m.strip->markerAt(m.strip->xOf(0.8)) == 1);
	CHECK(m.strip->markerAt(m.strip->xOf(0.2)) == 0);
	// AND A DRAG FROM THERE MOVES END, not the loop's marker.
	m.strip->dragForTest(1, m.strip->xOf(0.8), m.strip->xOf(0.6));
	CHECK(fieldNow(m, fs::Param::SampleEnd) == doctest::Approx(0.6).epsilon(0.01));
	CHECK(fieldNow(m, fs::Param::SampleLoopEnd) == doctest::Approx(1.0));
}

TEST_CASE("fm card: the fades are ramps with a dot each, at the fade's time over the file's length from Start and back from End, dragged along x; the crossfade's dot stands on the seam window") {
	MarkerRig m("ramps.wav"); // 4800 frames at 48 kHz: a tenth of a second; Start 0.2, End 0.8, a Forward loop over shares 0.25 .. 0.75 of that
	constexpr double kSeconds = 0.1;
	const auto set = [&](fs::Param p, double v) { m.r.f.head.setSource(0, p, v); };
	set(fs::Param::SampleFadeIn, std::log2(0.02)); // 20 ms: 0.2 of the file
	set(fs::Param::SampleFadeOut, std::log2(0.01)); // 10 ms: 0.1 of it
	set(fs::Param::SampleCrossfade, 0.2);
	m.refit();
	REQUIRE(m.strip->markerShown(4));
	REQUIRE(m.strip->markerShown(5));
	REQUIRE(m.strip->markerShown(6));
	// WHERE THE DOTS STAND, by their own restatement: Fade In from Start, Fade Out back from End, the seam window's start by the loop's share.
	CHECK(m.strip->markerCentre(4).x == doctest::Approx(m.strip->xOf(0.2 + 0.02 / kSeconds)).epsilon(1e-4));
	CHECK(m.strip->markerCentre(5).x == doctest::Approx(m.strip->xOf(0.8 - 0.01 / kSeconds)).epsilon(1e-4));
	const double l0 = 0.2 + 0.25 * 0.6, l1 = 0.2 + 0.75 * 0.6; // the loop's markers as fractions of the file
	CHECK(m.strip->markerCentre(6).x == doctest::Approx(m.strip->xOf(l1 - 0.2 * (l1 - l0))).epsilon(1e-4));
	// DRAGGED ALONG X, a dot writes the time it stands for.
	m.strip->dragForTest(4, m.strip->markerCentre(4), visage::Point { m.strip->xOf(0.5), m.strip->markerCentre(4).y });
	CHECK(fieldNow(m, fs::Param::SampleFadeIn) == doctest::Approx(std::log2((0.5 - 0.2) * kSeconds)).epsilon(0.01));
	m.strip->dragForTest(5, m.strip->markerCentre(5), visage::Point { m.strip->xOf(0.6), m.strip->markerCentre(5).y });
	CHECK(fieldNow(m, fs::Param::SampleFadeOut) == doctest::Approx(std::log2((0.8 - 0.6) * kSeconds)).epsilon(0.01));
	m.strip->dragForTest(6, m.strip->markerCentre(6), visage::Point { m.strip->xOf(0.56), m.strip->markerCentre(6).y });
	CHECK(fieldNow(m, fs::Param::SampleCrossfade) == doctest::Approx((l1 - 0.56) / (l1 - l0)).epsilon(0.01));
	// A DOT PULLED PAST ITS FLAG IS NOTHING: Fade In at Start is the control's lowest ("none").
	m.strip->dragForTest(4, m.strip->markerCentre(4), visage::Point { m.strip->xOf(0.1), m.strip->markerCentre(4).y });
	CHECK(fieldNow(m, fs::Param::SampleFadeIn) == doctest::Approx(-11.0));
}

TEST_CASE("fm card: the view maps the file onto the plot: x and fraction are each other's inverse inside it, a wheel zooms about the pointer, a horizontal wheel pans, nothing leaves the file or goes below 1/64") {
	MarkerRig m("zoom.wav");
	feathers::ui::SampleStrip& s = *m.strip;
	CHECK_FALSE(s.zoomed());
	const float left = s.xOf(0.0), right = s.xOf(1.0);
	s.setView(0.25, 0.75);
	CHECK(s.zoomed());
	CHECK(s.xOf(0.25) == doctest::Approx(left).epsilon(1e-4));
	CHECK(s.xOf(0.75) == doctest::Approx(right).epsilon(1e-4));
	CHECK(s.xOf(0.5) == doctest::Approx(0.5f * (left + right)).epsilon(1e-4));
	for (const double f : { 0.3, 0.5, 0.7 }) {
		CHECK(s.fractionOf(s.xOf(f)) == doctest::Approx(f).epsilon(1e-4));
	}
	// A WHEEL ZOOMS ABOUT THE POINTER: the fraction under it stays under it.
	s.setView(0.0, 1.0);
	const float x = s.xOf(0.3);
	s.wheelForTest(x, 0.0f, 1.0f);
	const auto [lo, hi] = s.view();
	CHECK(hi - lo == doctest::Approx(0.8).epsilon(1e-6));
	CHECK(s.fractionOf(x) == doctest::Approx(0.3).epsilon(1e-4));
	// A HORIZONTAL WHEEL PANS by a share of the view, either way, and stops at the file's edges.
	s.wheelForTest(x, 5.0f, 0.0f);
	CHECK(s.view().first < lo); // a positive delta carries the view toward the start
	for (int i = 0; i < 40; ++i) {
		s.wheelForTest(x, 5.0f, 0.0f);
	}
	CHECK(s.view().first == doctest::Approx(0.0));
	CHECK(s.view().second - s.view().first == doctest::Approx(0.8).epsilon(1e-6)); // the width is untouched by a pan
	// ZOOM IN WITHOUT END stops at 1/64; OUT stops at the whole file.
	for (int i = 0; i < 60; ++i) {
		s.wheelForTest(x, 0.0f, 1.0f);
	}
	CHECK(s.view().second - s.view().first == doctest::Approx(1.0 / 64.0).epsilon(1e-6));
	for (int i = 0; i < 60; ++i) {
		s.wheelForTest(x, 0.0f, -1.0f);
	}
	CHECK(s.view().first == doctest::Approx(0.0));
	CHECK(s.view().second == doctest::Approx(1.0));
}

TEST_CASE("fm card: a handle is dragged in the zoomed plot's own coordinates, past the edge it carries the view along, and a middle-button drag pans") {
	MarkerRig m("zoomdrag.wav", 0.45, 0.55);
	feathers::ui::SampleStrip& s = *m.strip;
	s.setView(0.4, 0.6);
	// START dragged to the plot's middle in the zoomed view writes the file fraction there, 0.5 (not the middle of the whole plot).
	s.dragForTest(0, s.xOf(0.45), s.xOf(0.5) - 0.0f);
	CHECK(fieldNow(m, fs::Param::SampleStart) == doctest::Approx(0.5).epsilon(0.01));
	m.r.f.head.setSource(0, fs::Param::SampleStart, 0.45);
	// PAST THE EDGE: the view moves toward where the hand went.
	const double before = s.view().first;
	s.dragForTest(0, s.xOf(0.45), -30.0f);
	CHECK(s.view().first < before);
	// A MIDDLE-BUTTON DRAG PANS BY WHAT THE HAND MOVED, in the view's own span: dragging right moves the view toward the start.
	s.setView(0.4, 0.6);
	const float w = static_cast<float>(s.width()) - 2.0f * feathers::ui::SampleStrip::kInset;
	visage::MouseEvent down = at(40.0f, 20.0f);
	down.button_id = visage::kMouseButtonMiddle;
	s.processMouseDown(down);
	visage::MouseEvent drag = at(40.0f + 0.5f * w, 20.0f);
	drag.button_id = visage::kMouseButtonMiddle;
	s.processMouseDrag(drag);
	s.processMouseUp(drag);
	CHECK(s.view().first == doctest::Approx(0.4 - 0.5 * 0.2).epsilon(1e-3)); // half a view to the left
	CHECK(s.view().second - s.view().first == doctest::Approx(0.2).epsilon(1e-6));
}

TEST_CASE("fm card: a marker's readout names it and says the control's own text while it is hovered or dragged; a double-click on a handle resets its control, a triple-click opens the typed field") {
	MarkerRig m("readout.wav");
	feathers::ui::SampleStrip& s = *m.strip;
	CHECK(s.readoutForTest().empty());
	const visage::Point end = s.markerCentre(1);
	s.processMouseMove(at(end.x, 30.0f));
	CHECK(s.readoutForTest().rfind("End ", 0) == 0);
	s.processMouseMove(at(s.xOf(0.5), 12.0f)); // away from every marker
	CHECK(s.readoutForTest().empty());
	// DOUBLE-CLICK RESETS (the house rule: double-click resets, triple-click types).
	s.processMouseDown(clicks(s.markerCentre(0).x, 30.0f, 1));
	s.processMouseUp(clicks(s.markerCentre(0).x, 30.0f, 1));
	s.processMouseDown(clicks(s.xOf(0.2), 30.0f, 2));
	s.processMouseUp(clicks(s.xOf(0.2), 30.0f, 2));
	CHECK(fieldNow(m, fs::Param::SampleStart) == doctest::Approx(0.0)); // the control's default
	CHECK_FALSE(s.typeInEditingForTest());
	s.processMouseDown(clicks(s.xOf(0.0), 30.0f, 3));
	s.processMouseUp(clicks(s.xOf(0.0), 30.0f, 3));
	CHECK(s.typeInEditingForTest()); // the third click opens the field
}

TEST_CASE("fm card: with an Offset the flags and dots stand where the offset puts them, a handle written there writes its base, and the bar slides the region and stops at the file's ends") {
	MarkerRig m("offset.wav"); // Start 0.2, End 0.8
	feathers::ui::SampleStrip& s = *m.strip;
	m.r.f.head.setSource(0, fs::Param::SampleOffset, 0.1);
	m.refit();
	// THE FLAGS STAND AT BASE PLUS THE SHIFT (0.1, inside the file): Start 0.3, End 0.9.
	CHECK(s.markerFraction(0) == doctest::Approx(0.3).epsilon(1e-6));
	CHECK(s.markerFraction(1) == doctest::Approx(0.9).epsilon(1e-6));
	CHECK(s.shift() == doctest::Approx(0.1).epsilon(1e-6));
	// DRAGGED, START WRITES ITS BASE: the place 0.4 less the shift 0.1.
	s.dragForTest(0, s.xOf(0.3), s.xOf(0.4));
	CHECK(fieldNow(m, fs::Param::SampleStart) == doctest::Approx(0.3).epsilon(0.01));
	m.r.f.head.setSource(0, fs::Param::SampleStart, 0.2);
	m.refit();
	// THE BAR SLIDES THE REGION BY THE HAND'S TRAVEL: 0.05 of the file to the right adds 0.05 to the Offset.
	const visage::Point centre = s.markerCentre(7);
	REQUIRE(s.grabAt(centre) == 7);
	s.dragForTest(7, centre, visage::Point { s.xOf(s.fractionOf(centre.x) + 0.05), centre.y });
	CHECK(fieldNow(m, fs::Param::SampleOffset) == doctest::Approx(0.15).epsilon(0.02));
	// AT THE FILE'S END IT STOPS: End 0.8 can go no further than 1.0, so the Offset is at most 0.2; at the start, at most -0.2 (Start 0.2).
	s.dragForTest(7, s.markerCentre(7), visage::Point { s.xOf(1.0) + 30.0f, s.markerCentre(7).y });
	CHECK(fieldNow(m, fs::Param::SampleOffset) == doctest::Approx(0.2).epsilon(1e-4));
	m.refit();
	s.dragForTest(7, s.markerCentre(7), visage::Point { -30.0f, s.markerCentre(7).y });
	CHECK(fieldNow(m, fs::Param::SampleOffset) == doctest::Approx(-0.2).epsilon(1e-4));
	// A DOUBLE-CLICK ON THE BAR RESETS IT.
	m.refit();
	s.processMouseDown(clicks(s.markerCentre(7).x, s.markerCentre(7).y, 1));
	s.processMouseUp(clicks(s.markerCentre(7).x, s.markerCentre(7).y, 1));
	s.processMouseDown(clicks(s.markerCentre(7).x, s.markerCentre(7).y, 2));
	s.processMouseUp(clicks(s.markerCentre(7).x, s.markerCentre(7).y, 2));
	CHECK(fieldNow(m, fs::Param::SampleOffset) == doctest::Approx(0.0).epsilon(1e-4));
}

TEST_CASE("fm card: on a card whose lane has not run no plot marker draws a modulation dot (a control nothing acts on reads its base), and a routed one still does once it runs") {
	MarkerRig m("undrawn.wav", 0.2, 0.8); // set through the host and never processed: the engine's resolved row still holds the defaults
	m.r.f.head.setSource(0, fs::Param::SampleFadeIn, std::log2(0.02));
	m.r.f.head.setSource(0, fs::Param::SampleOffset, 0.1);
	m.refit();
	for (int i = 0; i < feathers::ui::SampleStrip::kMarkerCount; ++i) {
		CAPTURE(i);
		if (!m.strip->markerShown(i)) {
			continue;
		}
		const feathers::ui::ModHandlePlan plan = m.strip->modPlanForTest(i);
		REQUIRE(plan.axes.size() == 1);
		CHECK_FALSE(plan.axes.front().hasDot);
		CHECK_FALSE(plan.axes.front().hasStroke);
	}
	CHECK_FALSE(m.strip->refresh()); // and nothing for the plot to repaint
	// THE CONTROL'S OWN READING IS ITS BASE: the display says no modulation.
	CHECK(m.strip->markerFraction(1) == doctest::Approx(0.9).epsilon(1e-6)); // End 0.8 + the 0.1 shift
	// A ROUTED MARKER STILL DRAWS ITS DOT once the lane has run (the existing modulated-marker case holds the geometry).
	rack::InnerChain* lane = fr::laneOf(m.r.f.head.storage, 0);
	lane->prepare(48000.0, 512);
	lane->bridge()->setRouteAmount(device::Source::core(0), device::Destination::control(m.r.f.head.source(0), static_cast<size_t>(fs::Param::SampleEnd)), 0.2f);
	lane->engine().setMacro(0, 1.0f);
	std::vector<float> l(512), r(512);
	for (int i = 0; i < 4; ++i) {
		lane->process(l.data(), r.data(), 512);
	}
	CHECK(m.strip->modPlanForTest(1).axes.front().hasDot);
}

TEST_CASE("fm card: the file's name and Load float below the flags' caps, not over them") {
	MarkerRig m("floating.wav");
	feathers::ui::FmSampleLine* line = m.card->sampleLineFrameForTest();
	feathers::ui::FmSampleChip* chip = m.card->loadChipForTest();
	REQUIRE((line != nullptr && chip != nullptr));
	// THE CAPS STAND AT THE PLOT'S VERY TOP (kInset - 3 .. kInset); the floating frames start below them, at the plot's coordinates.
	CHECK(line->y() - m.strip->y() >= feathers::ui::SampleStrip::kInset);
	CHECK(chip->y() - m.strip->y() >= feathers::ui::SampleStrip::kInset);
}

TEST_CASE("fm card: Loop is the house dropdown: its menu offers Off, Forward and Ping-pong, and a pick writes the index") {
	SamplePictureRig r;
	feathers::ui::ValueBox* box = r.card->sampleLoopForTest();
	REQUIRE(box != nullptr);
	CHECK(box->isVisible());
	r.f.head.setSource(0, fs::Param::SampleLoop, 0.0);
	(void)r.card->updateContent();
	REQUIRE(box->showChoiceMenu());
	visage::PopupMenuFrame* popup = menu_check::newestPopup(*box);
	REQUIRE(popup != nullptr);
	for (const char* label : { "Off", "Forward", "Ping-pong" }) {
		CAPTURE(label);
		CHECK(menu_check::findRow(*popup, feathers::ui::markedChoiceLabel(label, std::string(label) == "Off")) != nullptr); // the current one carries the mark
	}
	REQUIRE(menu_check::pickRow(*popup, feathers::ui::markedChoiceLabel("Ping-pong", false)));
	CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SampleLoop)) == 2.0);
}

TEST_CASE("fm card: Loop is an index (0 Off, 1 Forward, 2 Ping-pong): the strip shows the loop's markers for 1 and 2 and not for 0, and is told at each change") {
	SamplePictureRig r;
	const std::string a = SamplePictureRig::fileIn("fm_redraw_loop", "loop.wav", 3.0);
	REQUIRE(r.load(a));
	const auto setLoop = [&](double v) {
		r.f.head.setSource(0, fs::Param::SampleLoop, v);
		(void)r.card->updateContent();
	};
	setLoop(0.0);
	CHECK_FALSE(r.card->sampleStripForTest()->loopShownForTest());
	size_t strip = r.card->sampleStripToldForTest();
	for (const double loop : { 1.0, 2.0 }) {
		setLoop(loop);
		CHECK(r.f.head.lane(0)->fieldAt(r.f.head.source(0), static_cast<size_t>(fs::Param::SampleLoop)) == loop); // the field is the index, not a share
		CHECK(r.card->sampleStripForTest()->loopShownForTest());
		CHECK(r.card->sampleStripToldForTest() == strip + 1);
		strip = r.card->sampleStripToldForTest();
	}
	setLoop(0.0);
	CHECK_FALSE(r.card->sampleStripForTest()->loopShownForTest());
	CHECK(r.card->sampleStripToldForTest() == strip + 1);
}

TEST_CASE("fm card: a file dropped on a Sample oscillator's line loads by the Sampler's rule, a refused drop and each dialog-road failure leave the line with what was handed over, and a good load clears it") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	feathers::ui::FmSampleLine* line = card->sampleLineFrameForTest();
	REQUIRE(line != nullptr);
	CHECK(line->isVisible());
	CHECK(line->receivesDragDropFiles());
	CHECK(line->dragDropFileExtensionRegex() == std::string(feathers::fx::sampler::kAudioDropRegex));
	const void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
	REQUIRE(storage != nullptr);
	// A DROPPED FILE THAT IS NOT THERE.
	line->dropFiles({ "/nonexistent/dropped.wav" });
	(void)card->updateContent();
	CHECK(line->line() == std::string("Not loaded: ") + feathers::fx::sampler::reasonText(feathers::fx::sampler::LoadError::Missing) + " (/nonexistent/dropped.wav)");
	// THE DIALOG ROAD'S FAILURES.
	for (const char* why : { "The desktop portal did not answer", "No file dialog is available: no desktop portal, zenity or kdialog",
	                         "Not a local file: content://media/external/audio/7", "The file dialog closed without an answer" }) {
		CAPTURE(why);
		feathers::ui::FileDialogResult failed;
		failed.status = feathers::ui::FileDialogResult::Status::Failed;
		failed.error = why;
		card->sampleDialogAnsweredForTest(failed);
		CHECK(card->sampleLineForTest() == std::string("Not loaded: ") + why);
		CHECK(line->line() == card->sampleLineForTest());
	}
	// A GOOD DROP: loaded, named, the failure gone.
	const std::string path = feathers::test::fixtureSamplePath();
	line->dropFiles({ path });
	(void)card->updateContent();
	CHECK(fs::hasSample(storage));
	CHECK(fs::sampleLoadFailure(storage).empty());
	CHECK(line->line() == feathers::fx::sampler::displayName(path));
	// AND ITS PLOT: the file's peaks, the ones the Oscillator holds; shown in the Sample kind and in no other.
	feathers::ui::SampleStrip* plot = card->sampleStripForTest();
	REQUIRE(plot != nullptr);
	CHECK(plot->isVisible());
	CHECK_FALSE(plot->peaksForTest().empty());
	CHECK(plot->peaksForTest() == fs::samplePeaks(storage));
	CHECK(plot->receivesDragDropFiles()); // the plot is a drop target too
	f.kind(0, 1);
	card = f.card(0);
	CHECK_FALSE(card->sampleStripForTest()->isVisible());
}

TEST_CASE("fm card: a Sample oscillator's plot handles write their controls by value: Start and End as shares of the file, the loop's two as shares of the live Start .. End, both ways, at the extremes too") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
	f.head.setSource(0, fs::Param::SampleStart, 0.2);
	f.head.setSource(0, fs::Param::SampleEnd, 0.8);
	f.head.setSource(0, fs::Param::SampleLoop, 1.0); // Forward: the loop's handles are shown
	f.head.setSource(0, fs::Param::SampleLoopStart, 0.25);
	f.head.setSource(0, fs::Param::SampleLoopEnd, 0.75);
	card = f.card(0);
	feathers::ui::SampleStrip* plot = card->sampleStripForTest();
	REQUIRE(plot != nullptr);
	REQUIRE(plot->isVisible());
	REQUIRE(plot->width() > 40.0f);
	const auto field = [&](fs::Param p) { return static_cast<double>(f.head.lane(0)->fieldAt(f.head.source(0), static_cast<size_t>(p))); };
	// WHERE THE HANDLES STAND, restated: the loop's at s + share (e - s) of the file.
	CHECK(plot->markerFraction(0) == doctest::Approx(0.2).epsilon(1e-6));
	CHECK(plot->markerFraction(1) == doctest::Approx(0.8).epsilon(1e-6));
	CHECK(plot->markerFraction(2) == doctest::Approx(0.2 + 0.25 * 0.6).epsilon(1e-6));
	CHECK(plot->markerFraction(3) == doctest::Approx(0.2 + 0.75 * 0.6).epsilon(1e-6));
	// A DRAG OF EACH: the value written is the share the restatement gives for the pixel it lands on, and the handle is back on that pixel.
	struct Move {
		int marker;
		fs::Param param;
		double toFile; // where in the file it is dragged
	};
	for (const Move m : { Move { 2, fs::Param::SampleLoopStart, 0.32 }, Move { 3, fs::Param::SampleLoopEnd, 0.71 }, Move { 0, fs::Param::SampleStart, 0.1 }, Move { 1, fs::Param::SampleEnd, 0.9 } }) {
		CAPTURE(m.marker);
		const double s = field(fs::Param::SampleStart);
		const double e = field(fs::Param::SampleEnd);
		const float from = plot->xOf(plot->markerFraction(m.marker));
		const float to = plot->xOf(m.toFile);
		plot->dragForTest(m.marker, from, to);
		const double landed = plot->fractionOf(to);
		const double want = m.marker < 2 ? landed : (landed - s) / (e - s);
		CHECK(field(m.param) == doctest::Approx(want).epsilon(1e-5));
		CHECK(std::fabs(plot->xOf(plot->markerFraction(m.marker)) - to) < 0.5f); // and back: the share drawn where it was dropped
	}
	// THE EXTREMES: a loop end dragged past End is the share 1 (the region's end); with Start == End the region is Start .. the file's end.
	{
		const float to = plot->xOf(0.99);
		plot->dragForTest(3, plot->xOf(plot->markerFraction(3)), to);
		CHECK(field(fs::Param::SampleLoopEnd) == doctest::Approx(1.0));
		CHECK(plot->markerFraction(3) == doctest::Approx(field(fs::Param::SampleEnd)).epsilon(1e-6));
	}
	f.head.setSource(0, fs::Param::SampleStart, 0.5);
	f.head.setSource(0, fs::Param::SampleEnd, 0.5);
	f.head.setSource(0, fs::Param::SampleLoopStart, 0.5);
	CHECK(plot->markerFraction(2) == doctest::Approx(0.5 + 0.5 * 0.5).epsilon(1e-6)); // halfway between Start and the file's end
	plot->dragForTest(2, plot->xOf(plot->markerFraction(2)), plot->xOf(0.875));
	CHECK(field(fs::Param::SampleLoopStart) == doctest::Approx((plot->fractionOf(plot->xOf(0.875)) - 0.5) / 0.5).epsilon(1e-5));
	// LOOP OFF: the loop's handles are not caught.
	f.head.setSource(0, fs::Param::SampleLoop, 0.0);
	CHECK(plot->markerAt(plot->xOf(plot->markerFraction(2))) != 2);
}

TEST_CASE("fm card: every Sample control has a tooltip, and its card frame is a box, a switch or the plot") {
	for (const fs::Param p : { fs::Param::SamplePlay, fs::Param::SampleLoopStart, fs::Param::SampleLoopEnd, fs::Param::SampleCrossfade, fs::Param::SampleFadeIn, fs::Param::SampleFadeOut,
	                           fs::Param::SampleSpeed, fs::Param::SampleReverse, fs::Param::SampleKeyFollow, fs::Param::SampleStart, fs::Param::SampleEnd, fs::Param::SampleLoop, fs::Param::SampleRoot }) {
		CAPTURE(fs::kParamDescs[static_cast<size_t>(p)].key);
		const char* t = fs::kParamDescs[static_cast<size_t>(p)].tooltip;
		REQUIRE(t != nullptr);
		CHECK(std::strlen(t) > 20);
	}
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	for (const fs::Param p : { fs::Param::SamplePlay, fs::Param::SampleLoopStart, fs::Param::SampleLoopEnd, fs::Param::SampleCrossfade, fs::Param::SampleFadeIn, fs::Param::SampleFadeOut,
	                           fs::Param::SampleSpeed, fs::Param::SampleReverse, fs::Param::SampleKeyFollow }) {
		CAPTURE(fs::kParamDescs[static_cast<size_t>(p)].key);
		visage::Frame* frame = card->widgetForTest(p);
		REQUIRE(frame != nullptr);
		CHECK(frame->isVisible());
		CHECK(card->frameOfForTest(static_cast<size_t>(p)) == frame);
	}
}

TEST_CASE("fm card: a Sample oscillator's loop handles follow its Loop: Loop Start and Loop End stand on the plot while Loop is on, the Crossfade's dot only for Forward; no box stands for any of the plot's controls, and each is the plot's") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
	using P = fs::Param;
	for (const int mode : { 0, 1, 2 }) {
		CAPTURE(mode);
		f.head.setSource(0, P::SampleLoop, mode);
		card = f.card(0);
		(void)card->updateContent();
		feathers::ui::SampleStrip* plot = card->sampleStripForTest();
		REQUIRE(plot != nullptr);
		CHECK(plot->markerShown(2) == (mode != 0));
		CHECK(plot->markerShown(3) == (mode != 0));
		CHECK(plot->markerShown(6) == (mode == 1)); // a Ping-pong turns round at its ends: no seam to fade
		CHECK(plot->markerShown(0));
		CHECK(plot->markerShown(1));
		CHECK(plot->markerShown(4));
		CHECK(plot->markerShown(5));
		// THE LOOP'S OWN CONTROL IS ON THE FACE: all three choices, the one in force picked.
		CHECK(static_cast<int>(std::lround(card->sampleLoopForTest()->control().value())) == mode);
	}
	// NO BOX STANDS FOR A PLOT CONTROL: the card's frame for each is the plot.
	for (const P p : { P::SampleStart, P::SampleEnd, P::SampleLoopStart, P::SampleLoopEnd, P::SampleCrossfade, P::SampleFadeIn, P::SampleFadeOut, P::SampleOffset }) {
		CAPTURE(std::string(fs::kParamDescs[static_cast<size_t>(p)].key));
		CHECK(card->sampleBoxForTest(p) == nullptr);
		CHECK(card->widgetForTest(p) == card->sampleStripForTest());
	}
}

TEST_CASE("fm card: a Sample oscillator's handles stand on the plot, never past it; folded, the card shows a mini wave") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
	using P = fs::Param;
	struct Setting {
		double start, end, ls, le;
	};
	for (const Setting st : { Setting { 0.125, 0.875, 1.0 / 3.0, 2.0 / 3.0 }, Setting { 0.0, 1.0, 0.0, 1.0 }, Setting { 0.5, 0.52, 0.4, 0.6 } }) {
		CAPTURE(st.start);
		CAPTURE(st.end);
		f.head.setSource(0, P::SampleStart, st.start);
		f.head.setSource(0, P::SampleEnd, st.end);
		f.head.setSource(0, P::SampleLoop, 1.0);
		f.head.setSource(0, P::SampleLoopStart, st.ls);
		f.head.setSource(0, P::SampleLoopEnd, st.le);
		card = f.card(0);
		(void)card->updateContent();
		feathers::ui::SampleStrip* plot = card->sampleStripForTest();
		for (int m = 0; m < 7; ++m) {
			CAPTURE(m);
			if (!plot->markerShown(m)) {
				continue;
			}
			const visage::Point c = plot->markerCentre(m);
			CHECK(c.x >= 0.0f);
			CHECK(c.x <= static_cast<float>(plot->width()));
			CHECK(c.y >= -1.0f);
			CHECK(c.y <= static_cast<float>(plot->height()));
		}
	}
	// FOLDED: the mini wave, under the head, with the file's peaks.
	card->setFolded(true);
	CHECK(card->samplePictureForTest()->isVisible());
	CHECK(card->samplePictureForTest()->height() > 8.0f);
	CHECK(card->samplePictureForTest()->y() >= feathers::ui::FmSourceCard::foldedHeight() - 0.01f);
	CHECK(card->laneHeightAt(0.0f) >= card->samplePictureForTest()->y() + card->samplePictureForTest()->height());
	CHECK_FALSE(card->samplePictureForTest()->peaksForTest().empty());
	CHECK_FALSE(card->sampleStripForTest()->isVisible());
	card->setFolded(false);
	CHECK_FALSE(card->samplePictureForTest()->isVisible());
	CHECK(card->sampleStripForTest()->isVisible());
}

namespace {
/// THE SAMPLE KIND'S FRAMES ON THE CARD that are drawn now: the plot, every box and switch of the Sample's own.
std::vector<visage::Frame*> sampleFrames(const feathers::ui::FmSourceCard& card) {
	std::vector<visage::Frame*> out { card.sampleStripForTest(), card.sampleRootForTest(), card.sampleLoopForTest(), card.widgetForTest(fs::Param::Level), card.widgetForTest(fs::Param::Poly),
		                              card.sampleLineFrameForTest() };
	for (const fs::Param p : { fs::Param::SamplePlay, fs::Param::SampleSpeed, fs::Param::SampleReverse, fs::Param::SampleKeyFollow }) {
		out.push_back(card.sampleBoxForTest(p));
	}
	std::vector<visage::Frame*> shown;
	for (visage::Frame* f : out) {
		if (f != nullptr && f->isVisible()) {
			shown.push_back(f);
		}
	}
	return shown;
}
bool overlaps(const visage::Bounds& a, const visage::Bounds& b) {
	return a.x() < b.x() + b.width() - 0.01f && b.x() < a.x() + a.width() - 0.01f && a.y() < b.y() + b.height() - 0.01f && b.y() < a.y() + a.height() - 0.01f;
}
} // namespace

TEST_CASE("fm card: a Sample oscillator's card at the lane's widths and in the rack: every Sample frame inside the card, none over another; the plot is shorter in a row of cards (54 px, 64 in a column); with no file the plot is still a drop target") {
	for (const auto& [w, h] : { std::pair { 866.0f, 534.0f }, std::pair { 375.0f, 538.0f } }) {
		CAPTURE(w);
		FmFixture f(w, h);
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.lane(0)->drain();
		f.stage.update();
		feathers::ui::FmSourceCard* card = f.card(0);
		f.head.setSource(0, fs::Param::SampleLoop, 1.0);
		card = f.card(0);
		(void)card->updateContent();
		const std::vector<visage::Frame*> frames = sampleFrames(*card);
		REQUIRE(frames.size() >= 10);
		for (size_t i = 0; i < frames.size(); ++i) {
			const visage::Bounds b = frames[i]->bounds();
			CAPTURE(i);
			CHECK(b.width() > 4.0f);
			CHECK(b.x() >= -0.01f);
			CHECK(b.x() + b.width() <= card->width() + 0.01f);
			for (size_t j = i + 1; j < frames.size(); ++j) {
				CAPTURE(j);
				// THE NAME AND LOAD ARE OVER THE PLOT by design (inside it: the case for the plot's hits is its own).
				const auto overlay = [&](const visage::Frame* fr) { return fr == card->sampleLineFrameForTest() || fr == card->loadChipForTest(); };
				if (overlay(frames[i]) || overlay(frames[j])) {
					continue;
				}
				CHECK_FALSE(overlaps(b, frames[j]->bounds()));
			}
		}
		// THE PLOT'S HEIGHT BY THE LANE: 64 in a column of cards, 32 in a row (the FM stage's lanes, and a rack's), where the unit's height holds the card.
		CHECK(card->sampleStripForTest()->height() == doctest::Approx(card->laneAxis() == feathers::ui::FxCard::LaneAxis::Horizontal ? 54.0f : 64.0f));
		// (f) NO FILE: the plot is shown and takes a drop, which loads by the card's road.
		CHECK(card->sampleStripForTest()->isVisible());
		CHECK(card->sampleStripForTest()->peaksForTest().empty());
		CHECK(card->sampleStripForTest()->receivesDragDropFiles());
		const void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
		REQUIRE(storage != nullptr);
		CHECK_FALSE(fs::hasSample(storage));
		card->sampleStripForTest()->dropFiles({ feathers::test::fixtureSamplePath() });
		CHECK(fs::hasSample(storage));
		(void)card->updateContent();
		CHECK_FALSE(card->sampleStripForTest()->peaksForTest().empty());
	}
	// IN THE RACK (a row of cards): the plot is 32 px.
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	card->setPlace(-1, feathers::ui::FmLaneSends {});
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
	card->setBounds(0.0f, 0.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
	card->resized();
	CHECK(card->sampleStripForTest()->height() == doctest::Approx(54.0f));
	f.card(0); // back on the stage's road
}

TEST_CASE("fm card: a scale change re-lays a Sample oscillator's card: the plot and its boxes are their logical widths times the scale natively, at 1x and 1.75x") {
	visage::ApplicationEditor editor;
	editor.setBounds(0.0f, 0.0f, 400.0f, 700.0f);
	editor.setDpiScale(1.0f);
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	feathers::ui::FmSourceCard* card = f.card(0);
	visage::Frame* home = card->parent();
	editor.addChild(card);
	card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Vertical); // a column of cards (the synth's lane): the plot at its full 64
	card->setBounds(10.0f, 10.0f, 300.0f, card->laneHeightAt(300.0f));
	card->resized();
	(void)card->updateContent();
	CHECK(card->sampleStripForTest()->height() == doctest::Approx(64.0f));
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		// The card's logical bounds do not move. THIS CASE GUARDS THE OUTCOME ONLY: the visage this tree pins re-sets every frame's own bounds in
		// `Frame::setDpiScale` (visage_ui/frame.h), so the card's scale hook and its unconditional `setBounds` cannot be shown missing here (a
		// removed hook and a guarded `setBounds` both stay green). They are kept for a visage that does not.
		card->setDpiScale(scale);
		for (visage::Frame* fr : sampleFrames(*card)) {
			CHECK(std::abs(static_cast<float>(fr->nativeWidth()) - scale * fr->width()) <= 1.0f);
		}
		CHECK(std::abs(static_cast<float>(card->sampleStripForTest()->nativeWidth()) - scale * card->sampleStripForTest()->width()) <= 1.0f);
	}
	home->addChild(card);
}

TEST_CASE("fm card: captures of a Sample oscillator's card: open with a file in each Loop mode, folded, in the rack, and with no file (FEATHERS_FM_SAMPLE_CAPTURE_DIR names where; with none nothing is written)") {
	const char* dir = std::getenv("FEATHERS_FM_SAMPLE_CAPTURE_DIR");
	if (dir == nullptr || *dir == 0) {
		return;
	}
	struct Shot {
		const char* name;
		bool file;
		int loop;
		bool folded;
		bool rack;
		int style = 0; ///< the Play style: 0 Keyed, 1 Fixed, 2 Raw
		int stack = 1; ///< the stack's part count
		double start = 0.1;
		double end = 0.9;
		double offset = 0.0;
		double fadeIn = -11.0;
		double fadeOut = -8.97;
	};
	for (const Shot& s : { Shot { "fm_sample_loop_off", true, 0, false, false }, Shot { "fm_sample_loop_forward", true, 1, false, false }, Shot { "fm_sample_loop_pingpong", true, 2, false, false },
	                      Shot { "fm_sample_folded", true, 1, true, false }, Shot { "fm_sample_rack", true, 1, false, true }, Shot { "fm_sample_nofile", false, 0, false, false },
	                      Shot { "fm_sample_rack_raw", true, 1, false, true, 2 }, Shot { "fm_sample_rack_fixed", true, 1, false, true, 1 }, Shot { "fm_sample_rack_keyed_stack4", true, 1, false, true, 0, 4 }, Shot { "fm_sample_rack_handles_at_edges", true, 0, false, true, 0, 1, 0.0, 1.0 }, Shot { "fm_sample_rack_ramps_offset", true, 1, false, true, 0, 1, 0.2, 0.7, 0.1, -6.0, -6.5 } }) {
		visage::ApplicationEditor editor;
		const float w = 320.0f, h = 640.0f;
		const float scale = std::getenv("CAP_SCALE") != nullptr ? static_cast<float>(std::atof(std::getenv("CAP_SCALE"))) : 1.0f;
		editor.setDpiScale(scale);
		editor.setBounds(0.0f, 0.0f, w, h);
		editor.setWindowless(static_cast<int>(w), static_cast<int>(h));
		if (!visage::Renderer::instance().supported()) {
			MESSAGE("SKIP no renderer");
			return;
		}
		editor.onDraw() = [&editor](visage::Canvas& canvas) {
			canvas.setColor(ui::kVoid);
			canvas.fill(0.0f, 0.0f, editor.width(), editor.height());
		};
		FmFixture f;
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.lane(0)->drain();
		f.stage.update();
		feathers::ui::FmSourceCard* card = f.card(0);
		if (s.file) {
			REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
		}
		f.head.setSource(0, fs::Param::SampleStart, s.start);
		f.head.setSource(0, fs::Param::SampleEnd, s.end);
		f.head.setSource(0, fs::Param::SampleOffset, s.offset);
		f.head.setSource(0, fs::Param::SampleFadeIn, s.fadeIn);
		f.head.setSource(0, fs::Param::SampleFadeOut, s.fadeOut);
		f.head.setSource(0, fs::Param::SampleLoop, s.loop);
		f.head.setSource(0, fs::Param::SamplePlayStyle, s.style);
		f.head.setSource(0, fs::Param::StackCount, s.stack);
		f.head.setSource(0, fs::Param::SampleLoopStart, 0.3);
		f.head.setSource(0, fs::Param::SampleLoopEnd, 0.7);
		f.head.setSource(0, fs::Param::SampleCrossfade, 0.2); // a seam drawn for Forward, none for Ping-pong
		{
			// THE LANE RUNS A FEW BLOCKS, so each control's modulated reading has caught up with what was just set (an unrun lane still holds the defaults, which a plot's handles would draw as modulation dots).
			rack::InnerChain* lane = fr::laneOf(f.head.storage, 0);
			lane->prepare(48000.0, 512);
			std::vector<float> l(512), r(512);
			for (int i = 0; i < 4; ++i) {
				lane->process(l.data(), r.data(), 512);
			}
		}
		card = f.card(0);
		visage::Frame* home = card->parent();
		editor.addChild(card);
		if (s.rack) {
			card->setPlace(-1, feathers::ui::FmLaneSends {});
			card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
			card->setBounds(10.0f, 10.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		}
		else {
			card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Vertical);
			card->setFolded(s.folded);
			card->setBounds(10.0f, 10.0f, 300.0f, card->laneHeightAt(300.0f));
		}
		card->resized();
		(void)card->updateContent();
		for (int i = 0; i < 6; ++i) {
			editor.redrawAll();
			editor.drawWindow();
		}
		editor.takeScreenshot().save(std::string(dir) + "/" + s.name + ".png");
		home->addChild(card);
	}
}

TEST_CASE("fm card: a Sample oscillator's Load is live where a file dialog is, with a file and without, and says why where none is; with no file the plot has no Start and End handles and still takes a drop; the seam is drawn for Forward and not for Ping-pong") {
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	feathers::ui::SampleStrip* plot = card->sampleStripForTest();
	f.head.setSource(0, fs::Param::SampleStart, 0.2);
	f.head.setSource(0, fs::Param::SampleEnd, 0.8);
	card = f.card(0);
	(void)card->updateContent();
	// NO FILE. LOAD IS LIVE EXACTLY WHERE A FILE DIALOG CAN BE OPENED; elsewhere its tooltip says what to do instead.
	const auto loadSays = [&] {
		const char* t = card->loadChipForTest()->tooltipAt(visage::Point {});
		return t != nullptr ? std::string(t) : std::string();
	};
	CHECK(card->loadChipForTest()->available() == feathers::ui::FileDialog::available());
	if (!feathers::ui::FileDialog::available()) {
		CHECK(loadSays() == "No file dialog available here; drop a file onto the plot.");
	}
	CHECK(plot->markerAt(plot->xOf(0.2)) == -1);
	CHECK(plot->markerAt(plot->xOf(0.8)) == -1);
	CHECK(plot->receivesDragDropFiles());
	// A FILE.
	REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
	(void)card->updateContent();
	CHECK(card->loadChipForTest()->available() == feathers::ui::FileDialog::available());
	if (!feathers::ui::FileDialog::available()) {
		CHECK(loadSays() == "No file dialog available here; drop a file onto the plot.");
	}
	CHECK(plot->markerAt(plot->xOf(0.2)) == 0);
	CHECK(plot->markerAt(plot->xOf(0.8)) == 1);
	// THE SEAM: Forward with a crossfade of 20 % draws the window before the loop's end, a fifth of the loop wide; Ping-pong at the same 20 % draws none.
	f.head.setSource(0, fs::Param::SampleLoopStart, 0.25);
	f.head.setSource(0, fs::Param::SampleLoopEnd, 0.75);
	f.head.setSource(0, fs::Param::SampleCrossfade, 0.2);
	f.head.setSource(0, fs::Param::SampleLoop, 1.0);
	const double l0 = 0.2 + 0.25 * 0.6, l1 = 0.2 + 0.75 * 0.6;
	const auto [s0, s1] = plot->seamSpan();
	CHECK(s1 == doctest::Approx(l1).epsilon(1e-6));
	CHECK(s1 - s0 == doctest::Approx(0.2 * (l1 - l0)).epsilon(1e-5));
	f.head.setSource(0, fs::Param::SampleLoop, 2.0);
	const auto [p0, p1] = plot->seamSpan();
	CHECK(p1 - p0 == 0.0);
	f.head.setSource(0, fs::Param::SampleLoop, 0.0);
	CHECK(plot->seamSpan().second - plot->seamSpan().first == 0.0);
}

TEST_CASE("fm card: a Sample oscillator's box captions are drawn whole: Loop's labels fit in the rack at 1x and 1.75x, Speed and Key Follow at the lane's narrow width") {
	using P = fs::Param;
	const auto whole = [](const feathers::ui::ValueBox* b) {
		const std::optional<feathers::ui::LabelFace> face = b->labelFaceAt(visage::Point {});
		return face.has_value() && !face->cut;
	};
	(void)whole;
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		// THE RACK (a row of cards, 240 wide): Loop at Ping-pong.
		FmFixture f;
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.setSource(0, P::SampleLoop, 2.0);
		feathers::ui::FmSourceCard* card = f.card(0);
		card->setPlace(-1, feathers::ui::FmLaneSends {});
		card->setLaneAxis(feathers::ui::FxCard::LaneAxis::Horizontal);
		card->setBounds(0.0f, 0.0f, card->laneExtent(feathers::ui::kCardUnitHeight), feathers::ui::kCardUnitHeight);
		card->setDpiScale(scale);
		card->resized();
		(void)card->updateContent();
		CHECK(whole(card->sampleLoopForTest())); // Loop at Ping-pong: the dropdown shows its value whole
		for (const P p : { P::SampleSpeed, P::SampleKeyFollow }) {
			CAPTURE(std::string(fs::kParamDescs[static_cast<size_t>(p)].key));
			CHECK(whole(card->sampleValueBoxForTest(p)));
		}
		f.card(0);
	}
	// THE LANE'S NARROW WIDTH (the stage at 375).
	FmFixture f(375.0f, 538.0f);
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.setSource(0, P::SampleLoop, 2.0);
	feathers::ui::FmSourceCard* card = f.card(0);
	(void)card->updateContent();
	for (const P p : { P::SampleSpeed, P::SampleKeyFollow }) {
		CAPTURE(std::string(fs::kParamDescs[static_cast<size_t>(p)].key));
		CHECK(whole(card->sampleValueBoxForTest(p)));
	}
	CHECK(whole(card->sampleLoopForTest()));
}

#include "fx/sampler/sample_holder.h"
#include "plugin/ui/document_portal.h"

namespace {
int gRecallAsks = 0;
feathers::ui::portal::PortalAnswer notExported(const std::string&, bool) {
	++gRecallAsks;
	return { true, {}, {} };
}
std::string noHostPath(const std::string&) { return {}; }
/// A SCRATCH FOLDER of this process's own, removed with it.
struct RecallScratch {
	std::filesystem::path dir = std::filesystem::temp_directory_path() / ("feathers-fm-recall-" + std::to_string(static_cast<int>(::getpid())));
	RecallScratch() { std::filesystem::create_directories(dir); }
	~RecallScratch() {
		std::error_code ec;
		std::filesystem::remove_all(dir, ec);
	}
};
std::vector<uint8_t> fmSourceBody(const void* storage) {
	std::vector<uint8_t> out;
	const feathers::device::ByteSink sink { &out, [](void* ctx, const uint8_t* data, size_t bytes) {
		                                       auto* v = static_cast<std::vector<uint8_t>*>(ctx);
		                                       v->insert(v->end(), data, data + bytes);
	                                       } };
	REQUIRE(fs::kBodyOps.saveState(storage, sink));
	return out;
}
} // namespace

TEST_CASE("fm card: a Sample oscillator whose recalled file cannot be read asks the portal once: editor edits and the same body loaded again ask nothing more, and a hand load lets the next recall ask again") {
	namespace portal = feathers::ui::portal;
	namespace smp = feathers::fx::sampler;
	const RecallScratch s;
	const std::filesystem::path gone = s.dir / "host-only" / "tone.wav";
	std::filesystem::create_directories(gone.parent_path());
	std::filesystem::copy_file(feathers::test::fixtureSamplePath(), gone);
	portal::resetPortalSessionForTest();
	smp::forgetUnreachableRecalls();
	portal::setSandboxedForTest(true);
	portal::setPortalAskForTest(&notExported);
	gRecallAsks = 0;
	{
		FmFixture f;
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.lane(0)->drain();
		f.stage.update();
		feathers::ui::FmSourceCard* card = f.card(0); // the card installs the editor's portal roads
		REQUIRE(smp::documentPathFinder() == &portal::documentPathOf);
		void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
		REQUIRE(storage != nullptr);
		// A BODY NAMING A HOST FILE THAT IS THEN GONE: its recall cannot read it, and asks the portal once.
		REQUIRE(card->loadSampleFile(gone.string()));
		const std::vector<uint8_t> body = fmSourceBody(storage);
		std::filesystem::remove(gone);
		CHECK(gRecallAsks == 0); // a hand load asks nothing of the Documents portal
		REQUIRE(fs::kBodyOps.loadState(storage, body.data(), body.size()));
		CHECK_FALSE(fs::sampleLoadFailure(storage).empty()); // the recall's "Not loaded" line
		CHECK(gRecallAsks == 1);
		// EDITOR EDITS: the oscillator's own controls, the rack's, a re-lay of the stage and the card. No new ask.
		f.head.setSource(0, fs::Param::Level, 0.5);
		f.head.setSource(0, fs::Param::SampleStart, 0.25);
		f.head.lane(0)->drain();
		f.stage.update();
		card = f.card(0);
		(void)card->updateContent();
		CHECK(gRecallAsks == 1);
		// THE SAME BODY AGAIN (a reload, an undo): read from the host path, and the portal not asked.
		REQUIRE(fs::kBodyOps.loadState(storage, body.data(), body.size()));
		CHECK_FALSE(fs::sampleLoadFailure(storage).empty()); // the recall's "Not loaded" line
		CHECK(gRecallAsks == 1);
		// A HAND LOAD forgets what was unreachable: the next recall of it asks again.
		REQUIRE(card->loadSampleFile(feathers::test::fixtureSamplePath()));
		REQUIRE(fs::kBodyOps.loadState(storage, body.data(), body.size()));
		CHECK(gRecallAsks == 2);
	}
	// OUTSIDE A SANDBOX the same recall asks nothing at all.
	smp::forgetUnreachableRecalls();
	portal::setSandboxedForTest(false);
	{
		FmFixture f;
		f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
		f.head.lane(0)->drain();
		f.stage.update();
		(void)f.card(0);
		void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
		REQUIRE(storage != nullptr);
		std::filesystem::copy_file(feathers::test::fixtureSamplePath(), gone);
		REQUIRE(fs::loadSample(storage, gone.string()).ok);
		const std::vector<uint8_t> body = fmSourceBody(storage);
		std::filesystem::remove(gone);
		REQUIRE(fs::kBodyOps.loadState(storage, body.data(), body.size()));
		CHECK_FALSE(fs::sampleLoadFailure(storage).empty()); // the recall's "Not loaded" line
		CHECK(gRecallAsks == 2);
	}
	portal::setPortalAskForTest(nullptr);
	portal::setSandboxedForTest(std::nullopt);
	portal::resetPortalSessionForTest();
	smp::forgetUnreachableRecalls();
}

TEST_CASE("fm card: a portal document the host's path cannot be had for loads, and the Sample row says its place is good for this session only") {
	namespace smp = feathers::fx::sampler;
	const RecallScratch s;
	const std::filesystem::path docRoot = s.dir / "doc";
	const std::filesystem::path handed = docRoot / "a1b2c3" / "tone.wav";
	std::filesystem::create_directories(handed.parent_path());
	std::filesystem::copy_file(feathers::test::fixtureSamplePath(), handed);
	smp::setDocumentPortalRootsForTest({ docRoot.string() });
	REQUIRE(smp::documentPortalId(handed.string()) == std::optional<std::string>("a1b2c3"));
	FmFixture f;
	f.kind(0, static_cast<int>(fs::Kind::Sample) + 1);
	f.head.lane(0)->drain();
	f.stage.update();
	feathers::ui::FmSourceCard* card = f.card(0);
	smp::setHostPathMapper(&noHostPath); // after the card installed the editor's: the portal does not say the host's path
	REQUIRE(card->loadSampleFile(handed.string()));
	(void)card->updateContent();
	const void* storage = f.head.lane(0)->containerSurfaceOf(f.head.source(0));
	REQUIRE(storage != nullptr);
	CHECK(fs::hasSample(storage));
	const std::string expected = smp::displayName(handed.string()) + " · " + smp::kSessionOnlyNote;
	CHECK(card->sampleLineForTest() == expected);
	REQUIRE(card->sampleLineFrameForTest() != nullptr);
	CHECK(card->sampleLineFrameForTest()->line() == expected);
	smp::setHostPathMapper(nullptr);
	smp::setDocumentPortalRootsForTest({});
}
