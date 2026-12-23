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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "fx/clip/clip_types.h"
#include "fx/fmrack/fm_rack_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "mod/arp/pattern_types.h"
#include "rack/scene_table.h"
#include "rack/inner_chain.h"
#include "rack/rack_bridge.h"
#include "plugin/bridge_device_host.h"
#include "plugin/editor_lanes.h"
#include "plugin/gui_bridge.h"
#include "plugin/params.h"
#include "plugin/synth.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/mod_readout.h"
#include "plugin/ui/param_control.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <string>
#include <cmath>
#include <optional>
#include <vector>

// BACKLOG PU IN FEATHERS ITSELF: the readout's probe answered by the plugin's own block road
// (`publishEngineReadings` → `Synth::answerRouteProbe` → the lane engine), through `BridgeDeviceHost` — the host a
// Feathers card's controls hold. The motivating case exactly: a toggle macro at on into a Pattern's Scale.

using namespace feathers;
namespace pat = mod::arp::pat;

// SCENES' PER-SOUND EDITING IS SWITCHED OFF IN THE PRODUCT (`rack/scene_table.h`); the cases in this file that test the dormant code run with the switch on, and the cases
// that say what the product does with it off (an ordinary base edit, no offset, a saved member ignored) turn it off for their own length.
static const feathers::rack::ScenesOnForTest kScenesOnForThisBinary { true };

TEST_CASE("PU in Feathers: a Pattern's Scale in the strip, a macro at on, reads the label the engine plays") {
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	ParamBridge bridge;
	bridge.setBuiltInMacroRoutesAllowed(true); // a case about the table, not about the macros: it routes from a built-in macro as a plain source
	BridgeDeviceHost host { bridge };
	const size_t slot = bridge.addRackDevice(pat::kTraits.tag);
	REQUIRE(slot < kMaxRackSlots);
	const DeviceInstanceId id = bridge.rackDeviceAt(slot);
	const size_t scale = pat::at(0, pat::Field::Scale);
	const device::ParamDesc& desc = pat::kDescriptor.params[scale];
	params.setBase(static_cast<clap_id>(macroParam(0)), 1.0);
	const backplane::Source macro = backplane::Source::core(0);
	ui::ModState mod;
	ui::EditHistory history;
	ui::DeviceControl c(host, id, pat::kDescriptor, scale, &mod, &history);
	std::vector<float> l(256), r(256);
	const auto block = [&] {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), 256);
		publishEngineReadings(bridge, synth);
	};
	const double span = device::routeSpanOf(desc);
	for (const float amount : { 0.1f, 0.2f, 0.45f, 1.0f }) {
		CAPTURE(amount);
		host.setRouteAmount(macro, c.destination(), amount);
		(void)c.routeReadout(macro);
		block();
		const std::optional<ui::ModReadout> got = c.routeReadout(macro);
		REQUIRE(got.has_value());
		const int expected = std::clamp(static_cast<int>(std::lround(static_cast<double>(amount) * span)), 0,
		                                static_cast<int>(desc.max));
		CHECK(got->value == doctest::Approx(static_cast<double>(expected)));
		CHECK(got->text == c.textAt(static_cast<double>(expected)));
		block();
		CHECK(static_cast<double>(host.modulatedFieldAt(id, scale)) == doctest::Approx(got->value));
	}
}

TEST_CASE("PU in Feathers: a CORE parameter's readout is ParamSet's own resolve — macro curves, host-free, a clamped "
          "and a range-leaving destination") {
	// The synth's own knobs (`ParamControl`) resolve through `ParamSet`, not the lane engine: span `max − min`, a
	// macro read as a double through `throughTransfer`, no stepping, the range unless `offsetsMayLeaveRange`. The
	// readout calls `coreRouteTerm` and `landCore`, the two functions `ParamSet::resolved` calls, and the engine's
	// reference here is `ParamSet::resolved` itself.
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	ParamBridge bridge;
	bridge.setBuiltInMacroRoutesAllowed(true); // a case about the table, not about the macros: it routes from a built-in macro as a plain source
	ui::ModState mod;
	ui::EditHistory history;
	std::vector<float> l(256), r(256);
	const auto block = [&] {
		publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), 256);
		publishEngineReadings(bridge, synth);
	};
	constexpr double kMacro = 0.6;
	params.setBase(static_cast<clap_id>(macroParam(1)), kMacro);
	bridge.setValue(static_cast<clap_id>(macroParam(1)), kMacro);
	const backplane::Source macro = backplane::Source::core(1);
	for (const ParamId id : { ParamId::FineTune, ParamId::OscPhase }) {
		const ParamDesc* found = findParam(static_cast<clap_id>(id));
		REQUIRE(found != nullptr);
		const ParamDesc& desc = *found;
		const int destIndex = modDestinationIndexOf(id);
		REQUIRE(destIndex >= 0);
		const backplane::Destination dest = backplane::Destination::core(static_cast<size_t>(destIndex));
		ui::ParamControl c(bridge, &desc, &mod, &history);
		const double span = desc.max - desc.min;
		const double base = desc.min + 0.75 * span;
		params.setBase(static_cast<clap_id>(id), base);
		bridge.setValue(static_cast<clap_id>(id), base);
		for (const device::Transfer t : { device::Transfer::Lin, device::Transfer::Exp, device::Transfer::Log }) {
			for (const float amount : { 0.2f, 0.6f, -0.9f }) {
				CAPTURE(static_cast<int>(id));
				CAPTURE(static_cast<int>(t));
				CAPTURE(amount);
				bridge.setRouteAmount(macro, dest, amount);
				REQUIRE(bridge.setRouteTransfer(macro, dest, t));
				(void)c.routeReadout(macro);
				block();
				const std::optional<ui::ModReadout> got = c.routeReadout(macro);
				REQUIRE(got.has_value());
				// THE RESTATEMENT: base + amount × curve(macro) × (max − min), clamped unless it may leave.
				const double curved =
				    t == device::Transfer::Lin ? kMacro : static_cast<double>(device::shapeTransfer(t, static_cast<float>(kMacro)));
				double expected = base + static_cast<double>(amount) * curved * span;
				if (!desc.offsetsMayLeaveRange) {
					expected = std::clamp(expected, desc.min, desc.max);
				}
				CHECK(got->value == doctest::Approx(expected).epsilon(1e-9));
				// AND `ParamSet::resolved` — the engine's own answer at the amount the route now holds.
				block();
				CHECK(params.resolved(static_cast<clap_id>(id)) == doctest::Approx(got->value).epsilon(1e-12));
			}
		}
		bridge.setRouteAmount(macro, dest, 0.0f);
	}
}

TEST_CASE("bipolar-macro-core: a BIPOLAR macro into a core parameter — the readout, its sweep and ParamSet's resolve agree, "
          "both ways") {
	// The core resolve read a bipolar macro as its raw 0..1 position, so it played unipolar
	// while its ring drew both ways — and this readout's sweep had been written to match the engine (0..1 for a macro).
	// Now both read 2v - 1. THE RESTATEMENT: base + amount x (2v - 1) x span, its sweep base ± amount x span.
	// KNOWN-BAD: `ParamSet::macroReading` without the bipolar mask — the value and the engine checks go red.
	// KNOWN-BAD: the sweep's `lo` back to `(!probe.macro && bipolar) ? -1 : 0` — the lo check goes red.
	ParamSet params;
	Synth synth { params };
	synth.activate(48000.0, 4096);
	ParamBridge bridge;
	bridge.setBuiltInMacroRoutesAllowed(true); // a case about the table, not about the macros: it routes from a built-in macro as a plain source
	ui::ModState mod;
	ui::EditHistory history;
	std::vector<float> l(256), r(256);
	const auto block = [&] {
		publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), 256);
		publishEngineReadings(bridge, synth);
	};
	const ParamDesc& desc = *findParam(static_cast<clap_id>(ParamId::FineTune));
	const backplane::Destination dest =
	    backplane::Destination::core(static_cast<size_t>(modDestinationIndexOf(ParamId::FineTune)));
	const backplane::Source macro = backplane::Source::core(2);
	const double span = desc.max - desc.min;
	bridge.setMacroBipolar(2, true);
	ui::ParamControl c(bridge, &desc, &mod, &history);
	constexpr float kAmount = 0.3f;
	bridge.setRouteAmount(macro, dest, kAmount);
	for (const double v : { 0.0, 0.2, 0.5, 0.9, 1.0 }) {
		CAPTURE(v);
		params.setBase(static_cast<clap_id>(macroParam(2)), v);
		bridge.setValue(static_cast<clap_id>(macroParam(2)), v);
		(void)c.routeReadout(macro);
		block();
		const std::optional<ui::ModReadout> got = c.routeReadout(macro);
		REQUIRE(got.has_value());
		const double expected = static_cast<double>(kAmount) * (2.0 * v - 1.0) * span; // base 0
		CHECK(got->value == doctest::Approx(expected).epsilon(1e-9));
		CHECK(params.resolved(static_cast<clap_id>(ParamId::FineTune)) == doctest::Approx(got->value).epsilon(1e-12));
		CHECK(got->lo == doctest::Approx(-static_cast<double>(kAmount) * span));
		CHECK(got->hi == doctest::Approx(static_cast<double>(kAmount) * span));
	}
}

namespace {

namespace fr = feathers::fx::fmrack;

/// THE FM ENGINE ON A SYNTH AND A BRIDGE, as the plugin stands them: the head built, the scenes' owner handed to the bridge, two sounds live.
struct SceneStand {
	ParamSet params;
	Synth synth { params };
	ParamBridge bridge;
	DeviceInstanceId root = kNoInstance;
	rack::RackBridge* lane = nullptr;
	DeviceInstanceId source = kNoInstance;
	std::vector<float> l = std::vector<float>(256), r = std::vector<float>(256);

	/// WHETHER THE HOST'S TRANSPORT IS RECORDING, as the plugin registers it under its bridge (`rack/scene_log.h`).
	std::atomic<bool> recording { false };
	~SceneStand() {
		rack::setSceneRecording(&bridge, {});
		rack::setSceneWeights(&bridge, {});
	}
	SceneStand() {
		rack::setSceneRecording(&bridge, [this]() { return recording.load(); });
		rack::setSceneWeights(&bridge, [this](uint32_t sound, double* weight, uint32_t* winner) {
			const SoundWeights published = bridge.soundWeights();
			*weight = published.at(sound);
			double best = -1.0;
			*winner = 0;
			for (uint32_t i = 0; i < kMaxSounds; ++i) {
				if (published.isLive(i) && published.at(i) > best) {
					best = published.at(i);
					*winner = i;
				}
			}
			return true;
		});
		synth.activate(48000.0, 4096);
		params.setBase(static_cast<clap_id>(ParamId::OscType), static_cast<double>(OscType::Fm));
		params.setBase(static_cast<clap_id>(ParamId::Level), 1.0);
		params.setBase(static_cast<clap_id>(ParamId::VoiceLevel), 1.0);
		synth.setOuterGateMaker(&ParamBridge::outerGateOver, &bridge);
		synth.setSlotLinkMaker(&ParamBridge::slotLinkOver, &bridge); // as the plugin does: a control in the FM Rack takes its slot from the plugin's pool
		synth.setHostSlotBus(&bridge.slotBus());                      // and the engine applies the slots' host values to the controls they drive
		bridge.setSceneOwner(&synth.sceneOwner());
		REQUIRE(bridge.provisionRoot(true));
		root = bridge.rootDevice();
		sync();
		void* surface = bridge.fxBodies().surfaceOf(root);
		REQUIRE(surface != nullptr);
		lane = fr::laneOf(surface, 0)->bridge();
		source = lane->deviceAtPosition(0);
		REQUIRE(source != kNoInstance);
		blocks(2);
	}
	void sync() {
		(void)synth.provisionDevices(bridge.chainState(), bridge.publishedChains().sequence(), &bridge.fxBodies());
		(void)publishEditorLanes(bridge, params, synth);
	}
	void block() {
		synth.setPreview(bridge.preview()); // as the plugin hands it each block: solo holds one sound
		bridge.publishSoundWeights(synth.soundWeights());
		params.setWeightSources(synth.soundWeights());
		(void)publishEditorLanes(bridge, params, synth);
		synth.render(l.data(), r.data(), 256);
		publishEngineReadings(bridge, synth); // where the cards' rings read what the engine landed
	}
	void blocks(int n) {
		for (int i = 0; i < n; ++i) {
			block();
		}
	}
};

/// A LEFT-BUTTON MOUSE EVENT AT (x, y) in a widget's own coordinates, as the widget suites deliver one.
visage::MouseEvent at(float x, float y) {
	visage::MouseEvent event;
	event.relative_position = { 3.0f, -2.0f };
	event.position = { x, y };
	event.button_id = visage::kMouseButtonLeft;
	event.button_state = visage::kMouseButtonLeft;
	event.is_down = true;
	return event;
}

size_t fmSourceKey(const char* key) {
	namespace fsrc = feathers::fx::fmsource;
	for (size_t i = 0; i < fsrc::kDescriptor.params.size(); ++i) {
		if (std::string(fsrc::kDescriptor.params[i].key) == key) {
			return i;
		}
	}
	FAIL("no such key");
	return 0;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// SCENES, EDITING (the hosts' half): which sound a hand's edit goes to. With two or more live sounds an edit of a control the writer takes writes the
// named sound's offset and leaves the base; otherwise it writes the base as always. The widgets that show it come later.
// ---------------------------------------------------------------------------------------------

TEST_CASE("scenes editing: with two live sounds a card's edit writes the edited sound's offset and the base stays; with one live sound, or none named, it writes the base") {
	SceneStand s;
	BridgeDeviceHost host(s.bridge);
	const size_t master = static_cast<size_t>(fr::Param::Master);
	s.block(); // the plugin publishes the weights each block: two sounds live
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float base = host.baseFieldAt(s.root, master);
	const double span = feathers::device::routeSpanOf(fr::kDescriptor.params[master]);
	REQUIRE(base > 0.6f);

	// NO SOUND NAMED: the base.
	host.setField(s.root, master, 0.9f);
	CHECK(host.baseFieldAt(s.root, master) == 0.9f);
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) == 0.0f);
	host.setField(s.root, master, base);

	// SOUND B NAMED, TWO LIVE: the offset, by value; the base is untouched and the control shows the sound's value.
	s.bridge.setSoundEditTarget(1);
	CHECK(host.sceneControlOf(s.root, master).capable);
	CHECK(host.sceneControlOf(s.root, master).perSound);
	host.setField(s.root, master, 0.4f);
	CHECK(host.baseFieldAt(s.root, master) == base);
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) == static_cast<float>((0.4 - static_cast<double>(base)) / span));
	CHECK(host.sceneShownAt(s.root, master) == doctest::Approx(0.4f).epsilon(1e-6));
	s.bridge.setSoundEditTarget(0); // another sound shows the base: it has no offset of its own
	CHECK(host.sceneShownAt(s.root, master) == base);
	s.bridge.setSoundEditTarget(1);
	// AND IT PLAYS: with the puck on B, the engine lands the value the hand set.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 1.0);
	s.blocks(60);
	REQUIRE(s.synth.soundWeights().at(1) > 0.9);
	CHECK(s.bridge.rootModulatedFieldAt(master) == doctest::Approx(0.4f).epsilon(1e-3));

	// ONE LIVE SOUND: an edit writes the base, whoever is named.
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 0.0);
	s.blocks(4);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) == 1);
	host.setField(s.root, master, 0.7f);
	CHECK(host.baseFieldAt(s.root, master) == 0.7f);
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) == static_cast<float>((0.4 - static_cast<double>(base)) / span)); // not moved
}

TEST_CASE("scenes editing: a control out of reach or shared by flag writes the base and reads as shared") {
	SceneStand s;
	BridgeDeviceHost host(s.bridge);
	const size_t master = static_cast<size_t>(fr::Param::Master);
	s.block();
	s.bridge.setSoundEditTarget(1);
	// OUT OF REACH: a post-fx device.
	const size_t pos = s.bridge.addFxDevice("clip");
	REQUIRE(pos != kNoPosition);
	s.sync();
	s.blocks(3);
	const DeviceInstanceId clip = s.bridge.fxDeviceAt(pos);
	size_t clipControl = 0;
	while (clipControl < feathers::fx::clip::kDescriptor.params.size() && !feathers::fx::clip::kDescriptor.params[clipControl].modulatable) {
		++clipControl;
	}
	REQUIRE(clipControl < feathers::fx::clip::kDescriptor.params.size());
	CHECK_FALSE(host.sceneControlOf(clip, clipControl).capable);
	const float clipBefore = host.baseFieldAt(clip, clipControl);
	const double clipMid = 0.5 * (feathers::fx::clip::kDescriptor.params[clipControl].min + feathers::fx::clip::kDescriptor.params[clipControl].max);
	host.setField(clip, clipControl, static_cast<float>(clipMid));
	CHECK(host.baseFieldAt(clip, clipControl) == static_cast<float>(clipMid)); // the base
	CHECK(host.baseFieldAt(clip, clipControl) != clipBefore);
	// SHARED BY FLAG: the same control, opted out.
	CHECK(host.setScenePerSound(s.root, master, false));
	CHECK(host.sceneControlOf(s.root, master).capable);
	CHECK_FALSE(host.sceneControlOf(s.root, master).perSound);
	host.setField(s.root, master, 0.6f);
	CHECK(host.baseFieldAt(s.root, master) == 0.6f);
	CHECK(host.setScenePerSound(s.root, master, true));
	host.setField(s.root, master, 0.5f);
	CHECK(host.baseFieldAt(s.root, master) == 0.6f); // back to per sound: the base stands
}

TEST_CASE("scenes editing: a lane card inside the FM Rack follows the same rule through the gate's sound context, and with the context null it writes the base") {
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	s.block();
	const float base = s.lane->baseFieldAt(s.source, level);
	REQUIRE(base > 0.6f);
	// NO SOUND NAMED (the gate's reader answers false): the base, through the real FM Rack.
	s.lane->setField(s.source, level, 0.8f);
	CHECK(s.lane->baseFieldAt(s.source, level) == 0.8f);
	CHECK_FALSE(s.lane->sceneTable().has(s.source, "fmsrc_level"));
	s.lane->setField(s.source, level, base);
	// SOUND B NAMED: the offset, and the lane's card shows the sound's value.
	s.bridge.setSoundEditTarget(1);
	CHECK(s.lane->sceneControlOf(s.source, level).perSound);
	s.lane->setField(s.source, level, 0.3f);
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(0.3f - base).epsilon(1e-6));
	CHECK(s.lane->sceneShownAt(s.source, level) == doctest::Approx(0.3f).epsilon(1e-6));
	// A SWITCH IS SHARED UNTIL OPTED IN: the edit writes the base; opted in, it is B's offset.
	const size_t enabled = fmSourceKey("fmsrc_enabled");
	CHECK(s.lane->sceneControlOf(s.source, enabled).capable);
	CHECK_FALSE(s.lane->sceneControlOf(s.source, enabled).perSound);
	CHECK(s.lane->setScenePerSound(s.source, enabled, true));
	CHECK(s.lane->sceneControlOf(s.source, enabled).perSound);
	s.lane->setField(s.source, enabled, 0.0f);
	CHECK(s.lane->baseFieldAt(s.source, enabled) == 1.0f);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_enabled", 1) == -1.0f);
	// THE CONTEXT NULL AGAIN: the base.
	s.bridge.setSoundEditTarget(std::nullopt);
	s.lane->setField(s.source, level, 0.55f);
	CHECK(s.lane->baseFieldAt(s.source, level) == 0.55f);
}

// ---------------------------------------------------------------------------------------------
// SCENES, THE WIDGETS: the value a control shows, the undo of a per-sound edit, the mark, and the menu row.
// ---------------------------------------------------------------------------------------------

#include "plugin/ui/knob.h"
#include "plugin/ui/source_grid.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/mod_panel.h"
#include "plugin/ui/mod_route_menu.h"

TEST_CASE("scenes widgets: a per-sound edit's undo and redo write that sound's offset, whichever sound is named when they are pressed") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	ui::ModState mod;
	ui::EditHistory history;
	ui::DeviceControl c(host, s.root, fr::kDescriptor, master, &mod, &history);
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float base = host.baseFieldAt(s.root, master);
	const double span = device::routeSpanOf(fr::kDescriptor.params[master]);
	const auto offsetOf = [&](size_t sound) { return s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", sound); };
	const auto edit = [&](double v) {
		c.beginGesture();
		c.setValue(v);
		c.endGesture();
	};

	s.bridge.setSoundEditTarget(0);
	edit(0.7);
	CHECK(c.value() == doctest::Approx(0.7).epsilon(1e-6)); // the control shows the edited sound's value
	s.bridge.setSoundEditTarget(1);
	CHECK(c.value() == base); // another sound shows the base: it has no offset of its own
	edit(0.4);
	edit(0.3);
	const float onB = offsetOf(1);
	REQUIRE(onB == static_cast<float>((0.3 - static_cast<double>(base)) / span));
	CHECK(host.baseFieldAt(s.root, master) == base); // the base never moved

	// A IS NAMED NOW: undoing B's last edit restores B's earlier offset and leaves A untouched.
	s.bridge.setSoundEditTarget(0);
	const float onA = offsetOf(0);
	REQUIRE(history.canUndo());
	history.undo();
	CHECK(offsetOf(1) == doctest::Approx(static_cast<float>((0.4 - static_cast<double>(base)) / span)).epsilon(1e-5));
	CHECK(offsetOf(0) == onA);
	history.redo();
	CHECK(offsetOf(1) == onB);
	CHECK(offsetOf(0) == onA);
	CHECK(host.baseFieldAt(s.root, master) == base);

	// A BASE EDIT'S UNDO WRITES THE BASE even with a sound named: one live sound, an edit, then two sounds and a sound named.
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 0.0);
	s.blocks(4);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) == 1);
	edit(0.55);
	CHECK(host.baseFieldAt(s.root, master) == 0.55f);
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 1.0);
	s.blocks(4);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	s.bridge.setSoundEditTarget(1);
	history.undo();
	CHECK(host.baseFieldAt(s.root, master) == base); // the base came back; B's offset was not touched by it
	CHECK(offsetOf(1) == onB);
}

TEST_CASE("scenes widgets: the face marks a control as per sound exactly while an edit would go to a sound, and never a control the writer refuses") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	ui::DeviceControl c(host, s.root, fr::kDescriptor, master);
	ui::Knob knob(c, "Master", nullptr);
	s.block();
	CHECK_FALSE(knob.modLookFor(c).perSoundMark); // no sound named
	s.bridge.setSoundEditTarget(1);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	CHECK(knob.modLookFor(c).perSoundMark);
	// SHARED BY FLAG: no mark.
	CHECK(host.setScenePerSound(s.root, master, false));
	CHECK_FALSE(knob.modLookFor(c).perSoundMark);
	CHECK(host.setScenePerSound(s.root, master, true));
	CHECK(knob.modLookFor(c).perSoundMark);
	// ONE LIVE SOUND: an edit writes the base, so nothing is marked.
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 0.0);
	s.blocks(4);
	CHECK_FALSE(knob.modLookFor(c).perSoundMark);
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 1.0);
	s.blocks(4);
	// OUT OF REACH (a post-fx device): never marked.
	const size_t pos = s.bridge.addFxDevice("clip");
	REQUIRE(pos != kNoPosition);
	s.sync();
	s.blocks(3);
	const DeviceInstanceId clip = s.bridge.fxDeviceAt(pos);
	size_t clipControl = 0;
	while (!feathers::fx::clip::kDescriptor.params[clipControl].modulatable) {
		++clipControl;
	}
	ui::DeviceControl clipCtl(host, clip, feathers::fx::clip::kDescriptor, clipControl);
	ui::Knob clipKnob(clipCtl, "Clip", nullptr);
	CHECK_FALSE(clipKnob.modLookFor(clipCtl).perSoundMark);
}

TEST_CASE("scenes widgets: the right-click offers per sound only on a control that can be, names what it would do, and one pick flips it") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t enabled = static_cast<size_t>(fr::Param::Enabled);
	ui::DeviceControl sw(host, s.root, fr::kDescriptor, enabled); // a switch: shared by default
	const auto perSoundRow = [](const device::Modulatable& m) -> std::optional<ui::ControlMenuRow> {
		for (const ui::ControlMenuRow& row : ui::hostMenuRows(m)) {
			if (row.id == ui::kControlMenuPerSound) {
				return row;
			}
		}
		return std::nullopt;
	};
	REQUIRE(perSoundRow(sw).has_value());
	CHECK(perSoundRow(sw)->label == "Per sound");
	CHECK(perSoundRow(sw)->enabled);
	CHECK_FALSE(sw.sceneState().perSound);
	std::string displaced;
	CHECK(ui::chooseHostMenuEntry(sw, ui::kControlMenuPerSound, &displaced));
	CHECK(sw.sceneState().perSound);
	CHECK(perSoundRow(sw)->label == "Shared by all sounds");
	CHECK(ui::chooseHostMenuEntry(sw, ui::kControlMenuPerSound, &displaced));
	CHECK_FALSE(sw.sceneState().perSound);
	// A CONTINUOUS CONTROL IS PER SOUND BY DEFAULT, so the row offers to share it.
	ui::DeviceControl master(host, s.root, fr::kDescriptor, static_cast<size_t>(fr::Param::Master));
	REQUIRE(perSoundRow(master).has_value());
	CHECK(perSoundRow(master)->label == "Shared by all sounds");
	// NOTHING ON A CONTROL THE WRITER REFUSES: a post-fx device.
	const size_t pos = s.bridge.addFxDevice("clip");
	REQUIRE(pos != kNoPosition);
	s.sync();
	s.blocks(3);
	const DeviceInstanceId clip = s.bridge.fxDeviceAt(pos);
	size_t clipControl = 0;
	while (!feathers::fx::clip::kDescriptor.params[clipControl].modulatable) {
		++clipControl;
	}
	ui::DeviceControl clipCtl(host, clip, feathers::fx::clip::kDescriptor, clipControl);
	CHECK_FALSE(perSoundRow(clipCtl).has_value());
	CHECK_FALSE(ui::chooseHostMenuEntry(clipCtl, ui::kControlMenuPerSound, &displaced));
}

TEST_CASE("scenes widgets: what a hand reads is the edited sound's value everywhere, so a custom-drawn card's plot, its fields-edit undo and its reads agree with where an edit goes") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	ui::EditHistory history;
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float base = host.baseFieldAt(s.root, master);
	s.bridge.setSoundEditTarget(1);
	host.setField(s.root, master, 0.35f);
	// THE READ A CARD'S PLOT MAKES (`fieldAt`) IS THE SOUND'S VALUE; the stored base is another question.
	CHECK(host.fieldAt(s.root, master) == doctest::Approx(0.35f).epsilon(1e-6));
	CHECK(host.baseFieldAt(s.root, master) == base);
	s.bridge.setSoundEditTarget(0);
	CHECK(host.fieldAt(s.root, master) == base);
	// A FIELDS EDIT (the record the pads and drawn cards use) taken on B undoes on B whichever sound is named when it is pressed.
	s.bridge.setSoundEditTarget(1);
	ui::DeviceFieldsGesture gesture;
	gesture.begin(host, s.root, master, 1);
	host.setField(s.root, master, 0.8f);
	REQUIRE(gesture.end(host, &history, "Drag"));
	const float onB = s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1);
	s.bridge.setSoundEditTarget(0);
	history.undo();
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 0) == 0.0f); // A untouched
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) != onB); // B's offset went back
	CHECK(host.baseFieldAt(s.root, master) == base);
	s.bridge.setSoundEditTarget(1);
	CHECK(host.fieldAt(s.root, master) == doctest::Approx(0.35f).epsilon(1e-5));
	s.bridge.setSoundEditTarget(0);
	history.redo();
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) == onB);
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 0) == 0.0f);
}

#include "plugin/ui/fader_pill.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/vertical_fader.h"

TEST_CASE("scenes widgets: every face that drives a per-sound control marks it, and an opted-in switch shows it; none marks a control the writer refuses") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	const size_t enabled = static_cast<size_t>(fr::Param::Enabled);
	ui::DeviceControl level(host, s.root, fr::kDescriptor, master);
	ui::DeviceControl sw(host, s.root, fr::kDescriptor, enabled); // a switch: shared until opted in
	ui::ValueBox box(level, "Master");
	ui::VerticalFader fader(level, "Master");
	ui::FaderPill pill(level, "Master");
	ui::SwitchChip chip(sw, "On");
	s.block();
	s.bridge.setSoundEditTarget(1);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	// A PER-SOUND CONTINUOUS CONTROL: every face over it carries the mark.
	CHECK(box.modLookFor(level).perSoundMark);
	CHECK(fader.modLookFor(level).perSoundMark);
	CHECK(pill.modLookFor(level).perSoundMark);
	// A SWITCH IS SHARED BY DEFAULT: unmarked; opted in, the chip shows it; opted out again, it does not.
	CHECK_FALSE(chip.modLookFor(sw).perSoundMark);
	REQUIRE(host.setScenePerSound(s.root, enabled, true));
	CHECK(chip.modLookFor(sw).perSoundMark);
	REQUIRE(host.setScenePerSound(s.root, enabled, false));
	CHECK_FALSE(chip.modLookFor(sw).perSoundMark);
	// NO SOUND NAMED, SHARED BY FLAG: no face marks.
	s.bridge.setSoundEditTarget(std::nullopt);
	CHECK_FALSE(box.modLookFor(level).perSoundMark);
	s.bridge.setSoundEditTarget(1);
	REQUIRE(host.setScenePerSound(s.root, master, false));
	CHECK_FALSE(box.modLookFor(level).perSoundMark);
	CHECK_FALSE(fader.modLookFor(level).perSoundMark);
	CHECK_FALSE(pill.modLookFor(level).perSoundMark);
}

#include "plugin/device_preset.h"

TEST_CASE("scenes presets: a preset saves the BASE with a sound named, and a load writes the base and leaves every offset alone") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float b0 = s.lane->baseFieldAt(s.source, level);
	// SOUND B NAMED, an offset on it: the control SHOWS 0.3, the base is b0.
	s.bridge.setSoundEditTarget(1);
	s.lane->setField(s.source, level, 0.3f);
	REQUIRE(s.lane->fieldAt(s.source, level) == doctest::Approx(0.3f).epsilon(1e-6));
	const float offsetOnB = s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1);
	REQUIRE(offsetOnB != 0.0f);

	// SAVE: the preset's value is the base, not the sound's.
	std::vector<uint8_t> bytes;
	REQUIRE(feathers::captureDevicePreset(*s.lane, fsrc::kDescriptor, s.source, &bytes));
	feathers::DevicePresetContents saved;
	REQUIRE(feathers::readDevicePreset(bytes, &saved, &fsrc::kDescriptor));
	REQUIRE(level < saved.field.size());
	CHECK(saved.field[level] == b0);

	// LOAD, with B still named and the base moved elsewhere: the base comes back, B's offset is where it was.
	s.bridge.setSoundEditTarget(std::nullopt);
	s.lane->setField(s.source, level, 0.9f);
	CHECK(s.lane->baseFieldAt(s.source, level) == 0.9f);
	s.bridge.setSoundEditTarget(1);
	CHECK(feathers::applyDevicePreset(*s.lane, fsrc::kDescriptor, s.source, bytes) == feathers::DevicePresetLoad::Loaded);
	CHECK(s.lane->baseFieldAt(s.source, level) == b0);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == offsetOnB);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == 0.0f);
}

TEST_CASE("scenes undo: a strip-style row edit (an LFO shape, an MSEG, a bend) in reach undoes on the sound it was edited on, whichever sound is named") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	const size_t fine = fmSourceKey("fmsrc_fine");
	s.block();
	ui::EditHistory history;
	// THE FIELD-RUN RECORDS' MECHANISM (`FieldSounds`), taken on B over two controls of one device, as a row-writing record takes it.
	s.bridge.setSoundEditTarget(1);
	const ui::FieldSounds sounds(*s.lane, s.source, level, 1);
	CHECK(sounds.at(level) == std::optional<uint32_t> { 1u });
	CHECK_FALSE(sounds.at(level + 5).has_value()); // outside the run: the base
	s.lane->setField(s.source, level, 0.25f);
	s.bridge.setSoundEditTarget(0);
	// UNDO WRITES B'S OFFSET (and not A's), because the record kept B.
	s.lane->setFieldAs(s.source, level, s.lane->baseFieldAt(s.source, level), sounds.at(level));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == 0.0f);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == 0.0f);
	(void)fine;
	(void)history;
}

// ---------------------------------------------------------------------------------------------
// SCENES, REACH BY SWEEP AND THE STRIP REFUSAL.
// ---------------------------------------------------------------------------------------------

#include "mod/lfo/lfo_types.h"
#include "plugin/device_registry.h"

TEST_CASE("scenes reach: the strip refuses every write, an LFO in it included, and an edit there writes the base even with two sounds live") {
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	s.bridge.setSoundEditTarget(1);
	const size_t slot = s.bridge.addRackDevice(mod::lfo::kTraits.tag);
	REQUIRE(slot != kNoPosition);
	const DeviceInstanceId lfo = s.bridge.rackDeviceAt(slot);
	REQUIRE(lfo != kNoInstance);
	s.sync();
	s.blocks(3);
	const rack::RackEngine& engine = s.synth.laneForTest().engineForTest();
	REQUIRE(engine.slotOf(lfo) != rack::RackEngine::kNoSlot);
	CHECK_FALSE(engine.sceneReaches(engine.slotOf(lfo)));
	size_t control = 0;
	size_t modulatable = 0;
	for (const device::ParamDesc& p : mod::lfo::kDescriptor.params) {
		if (p.modulatable && !p.stepped) {
			modulatable++;
			CHECK_FALSE(s.synth.sceneOwner().setOffset(lfo, p.key, 1, 0.1f));
			CHECK_FALSE(s.synth.sceneOwner().setFlag(lfo, p.key, rack::SceneFlag::PerSound));
			CHECK_FALSE(host.sceneControlOf(lfo, control).capable);
			const float before = host.baseFieldAt(lfo, control);
			const double mid = 0.5 * (p.min + p.max);
			host.setField(lfo, control, static_cast<float>(mid));
			CHECK(host.baseFieldAt(lfo, control) == static_cast<float>(mid)); // the BASE took it
			CHECK(host.fieldAt(lfo, control) == static_cast<float>(mid));
			CHECK_FALSE(s.bridge.fxBodies().scenes().has(lfo, p.key));
			(void)before;
		}
		++control;
	}
	CHECK(modulatable > 3); // the sweep saw the device's destinations
}

TEST_CASE("scenes reach, by sweep: in reach every destination takes an offset that reads back and moves the engine's value by the restated amount, every non-destination is refused; out of reach every write is refused, for every registered device") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	s.bridge.setSoundEditTarget(1); // sound B is the edit target throughout: a refused control must then write the base
	const rack::RackEngine& rootEngine = s.synth.laneForTest().engineForTest();
	rack::SceneOwner& owner = s.lane->sceneOwner();
	size_t inReach = 0, destinations = 0, refusedNon = 0, outOfReach = 0, stripTried = 0;
	for (const device::Descriptor& d : feathers::kDevices) {
		// IN REACH: inside the FM Rack's lane (where the lane takes the device).
		const DeviceInstanceId id = s.lane->addDevice(d.traits.tag);
		if (id == kNoInstance) {
			continue;
		}
		s.lane->drain();
		s.blocks(2);
		if (s.lane->descriptorOf(id) == nullptr) {
			continue;
		}
		++inReach;
		struct Placed {
			size_t control;
			double base;
			float offset;
		};
		std::vector<Placed> expected;
		for (size_t c = 0; c < d.params.size(); ++c) {
			const device::ParamDesc& p = d.params[c];
			if (p.key == nullptr) {
				continue;
			}
			const bool exempt = device::sameTag(d.traits.tag, "plugin"); // the hosted Plugin's rows are never per sound
			const bool byDefault = p.modulatable && p.unit != device::Unit::Choice && !exempt;
			const float off = 0.1f;
			const bool took = owner.setOffset(id, p.key, 1, off);
			// A REFUSED CONTROL WRITES THE BASE even with a sound named and two live: no table entry, and what a hand reads is the base.
			const auto writesBase = [&] {
				if (d.container != nullptr) {
					return; // a container's own controls are structural: not driven in a sweep
				}
				s.lane->setField(id, c, static_cast<float>(0.5 * (p.min + p.max)));
				CHECK_FALSE(s.lane->sceneTable().has(id, p.key));
				CHECK(s.lane->fieldAt(id, c) == s.lane->baseFieldAt(id, c));
			};
			if (exempt) {
				CHECK_FALSE(took);
				writesBase();
				continue;
			}
			if (!p.modulatable) {
				CHECK_FALSE(took); // a non-destination is refused
				++refusedNon;
				writesBase();
				continue;
			}
			if (!byDefault) {
				CHECK_FALSE(took); // a switch or Choice is shared until opted in
				writesBase();
				continue;
			}
			CAPTURE(std::string(d.traits.tag));
			CAPTURE(std::string(p.key));
			REQUIRE(took);
			CHECK(s.lane->sceneTable().offsetOf(id, p.key, 1) == off); // reads back by value
			++destinations;
			expected.push_back({ c, s.lane->baseFieldAt(id, c), off });
		}
		// THE RESOLVED VALUE, BY VALUE, AT THREE PUCK POSITIONS: on B, on A, and between. Continuous: base + w_B * offset * span (the weight as the
		// synth reads it), landed as declared. Stepped: the strongest sound's offset (B on B, A's none on A), so only the unambiguous ends are asked.
		for (const double path : { 1.0, 0.0, 0.5 }) {
			s.params.setBase(static_cast<clap_id>(ParamId::Path), path);
			s.blocks(14);
			const double wB = s.synth.soundWeights().at(1);
			for (const Placed& e : expected) {
				const device::ParamDesc& p = d.params[e.control];
				CAPTURE(std::string(d.traits.tag));
				CAPTURE(std::string(p.key));
				CAPTURE(path);
				if (p.stepped && path == 0.5) {
					continue;
				}
				const double span = device::routeSpanOf(p);
				double want = e.base + (p.stepped ? (path == 1.0 ? 1.0 : 0.0) : wB) * static_cast<double>(e.offset) * span;
				if (p.stepped) {
					want = std::round(want);
				}
				if (!p.offsetsMayLeaveRange) {
					want = std::clamp(want, p.min, p.max);
				}
				const double tol = 1e-3 * std::max(1.0, span);
				CHECK(static_cast<double>(s.lane->modulatedFieldAt(id, e.control)) == doctest::Approx(want).epsilon(1e-3).scale(tol));
			}
		}
		// AND THE SAME DEVICE OUT OF REACH, in the post-fx lane and in the strip: every write refused.
		const size_t fxPos = s.bridge.addFxDevice(d.traits.tag);
		if (fxPos != kNoPosition) {
			s.sync();
			s.blocks(3); // the audio thread adopts the device: until it does, a refusal would mean only "not here yet"
			const DeviceInstanceId fxId = s.bridge.fxDeviceAt(fxPos);
			REQUIRE(s.synth.laneForTest().engineForTest().slotOf(fxId) != rack::RackEngine::kNoSlot);
			for (const device::ParamDesc& p : d.params) {
				if (p.key != nullptr) {
					CHECK_FALSE(s.synth.sceneOwner().setOffset(fxId, p.key, 1, 0.1f));
					CHECK_FALSE(s.synth.sceneOwner().setFlag(fxId, p.key, rack::SceneFlag::PerSound));
					++outOfReach;
				}
			}
			s.bridge.removeFxDevice(fxPos);
			s.sync();
		}
		const size_t stripPos = s.bridge.addRackDevice(d.traits.tag);
		if (stripPos != kNoPosition) {
			s.sync();
			s.blocks(3);
			const DeviceInstanceId stripId = s.bridge.rackDeviceAt(stripPos);
			REQUIRE(s.synth.laneForTest().engineForTest().slotOf(stripId) != rack::RackEngine::kNoSlot);
			for (const device::ParamDesc& p : d.params) {
				if (p.key != nullptr) {
					CHECK_FALSE(s.synth.sceneOwner().setOffset(stripId, p.key, 1, 0.1f));
					++stripTried;
				}
			}
			s.bridge.removeRackDevice(stripPos);
			s.sync();
		}
		s.lane->removeDevice(id);
		s.lane->drain();
	}
	(void)rootEngine;
	(void)fsrc::kTraits;
	// THE SWEEP SAW WHAT IT CLAIMS: many devices, many destinations, non-destinations, and both out-of-reach roads.
	CHECK(inReach > 20);
	CHECK(destinations > 100);
	CHECK(refusedNon > 20);
	CHECK(outOfReach > 100);
	CHECK(stripTried > 20);
}

TEST_CASE("scenes host: a control the DAW holds (Pinned or Anchored) is edited per sound like any other: B's offset takes the hand, the base and the host's outbox are untouched, the whole knob travel is reachable, and the root's and a lane card's alike") {
	namespace hs = feathers::hostslots;
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl card(host, s.root, fr::kDescriptor, master);
	ui::DeviceControl laneCard(*s.lane, s.source, feathers::fx::fmsource::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	s.bridge.setSoundEditTarget(1);
	const auto drain = [&] {
		size_t n = 0;
		s.bridge.slotOutbox().drain([&n](hs::SlotEventKind, uint16_t, float) noexcept { ++n; return true; });
		return n;
	};
	// THE DAW HOLDS BOTH: the root's is pinned, then written by the host (Anchored); the lane's is pinned.
	std::string displaced;
	host.setField(s.root, master, 0.5f);
	REQUIRE(host.exposeToHost(s.root, master, &displaced));
	(void)s.bridge.serviceSlotRoads();
	s.blocks(4);
	const uint32_t slot = s.bridge.hostSlotStatusOf(s.root, master).slot;
	REQUIRE(slot != hs::kNoSlot);
	s.bridge.slotBus().onHostTouched(slot);
	s.bridge.slotBus().onHostValue(slot, 0.5f);
	(void)s.bridge.serviceSlotRoads();
	s.blocks(8);
	(void)s.bridge.serviceSlotRoads();
	REQUIRE(s.bridge.hostSlotStatusOf(s.root, master).state == device::HostSlotStatus::State::Anchored);
	REQUIRE(s.lane->exposeToHost(s.source, level, &displaced));
	(void)s.bridge.serviceSlotRoads();
	(void)s.lane->service();
	s.blocks(4);
	CHECK(host.sceneControlOf(s.root, master).perSound);
	CHECK(s.lane->sceneControlOf(s.source, level).perSound);
	// ANOTHER SOUND HOLDS -0.7 ON THE ROOT'S, so the hand's reach to the ends is not limited by it.
	REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 0, -0.7f));
	const float laneBase = s.lane->baseFieldAt(s.source, level);
	(void)drain();
	for (const double v : { 1.0, 0.0, 0.35 }) {
		card.beginGesture();
		card.setValue(v);
		card.endGesture();
		CHECK(card.value() == doctest::Approx(v).epsilon(1e-5));
		CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.5f).epsilon(1e-6));
		CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) == doctest::Approx(static_cast<float>(v - 0.5)).epsilon(1e-5));
	}
	laneCard.beginGesture();
	laneCard.setValue(0.3);
	laneCard.endGesture();
	CHECK(s.lane->baseFieldAt(s.source, level) == laneBase);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.3 - static_cast<double>(laneBase))).epsilon(1e-5));
	// THE HOST HEARD NOTHING: no Begin, no Value, no End, by count.
	CHECK(drain() == 0);
	// AND THE PUCK ON B PLAYS THE HAND'S VALUE; THE PUCK ON A PLAYS BASE + A'S OFFSET, clamped at the range's end.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 1.0);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(1) > 0.99);
	CHECK(static_cast<double>(s.bridge.rootModulatedFieldAt(master)) == doctest::Approx(0.35).epsilon(1e-4));
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(0) > 0.99);
	CHECK(std::abs(static_cast<double>(s.bridge.rootModulatedFieldAt(master))) < 1e-4); // 0.5 - 0.7 clamps at the bottom
}

TEST_CASE("scenes host: a Shared control sends the host a gesture and a value, as any host parameter does") {
	namespace hs = feathers::hostslots;
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	ui::DeviceControl card(host, s.root, fr::kDescriptor, master);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setSoundEditTarget(1);
	REQUIRE(host.setScenePerSound(s.root, master, false));
	std::string displaced;
	REQUIRE(host.exposeToHost(s.root, master, &displaced));
	(void)s.bridge.serviceSlotRoads();
	s.blocks(4);
	s.bridge.slotOutbox().drain([](hs::SlotEventKind, uint16_t, float) noexcept { return true; });
	card.beginGesture();
	card.setValue(0.8);
	card.endGesture();
	std::vector<hs::SlotEventKind> kinds;
	s.bridge.slotOutbox().drain([&kinds](hs::SlotEventKind k, uint16_t, float) noexcept { kinds.push_back(k); return true; });
	REQUIRE(kinds.size() >= 3);
	CHECK(kinds.front() == hs::SlotEventKind::Begin);
	CHECK(kinds.back() == hs::SlotEventKind::End);
	CHECK(std::count(kinds.begin(), kinds.end(), hs::SlotEventKind::Value) >= 1);
	CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.8f).epsilon(1e-5)); // the base, for every sound
	for (size_t sound = 0; sound < 8; ++sound) {
		CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", sound) == 0.0f); // no offset anywhere: the base took it
	}
	// THE DRAIN DOES NOT SNAP IT BACK: after the hand's gesture the converger rebuilds and the engine re-applies the host's last value over the base
	// (`lastGen_` forgotten at a rebuild), and that last value is the hand's own, which the bus took.
	s.sync();
	(void)s.bridge.serviceSlotRoads();
	s.blocks(12);
	(void)s.bridge.serviceSlotRoads();
	s.blocks(12);
	CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.8f).epsilon(1e-5));
	CHECK(static_cast<double>(s.bridge.rootModulatedFieldAt(master)) == doctest::Approx(0.8).epsilon(1e-4));
}

TEST_CASE("scenes gesture: a drag's writes all go where its first step decided, however the selection, a solo or the stack moves meanwhile, and the finished gesture says where they went in one log line") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	std::vector<std::string> lines;
	// THE ROAD THE PLUGIN USES: its log is found by the bridge pointer the lane's gate carries, so the FM Rack's own cards reach it.
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) { // the end lines; the begin lines have a case of their own
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float base = s.lane->baseFieldAt(s.source, level);
	s.bridge.setSoundEditTarget(1);

	knob.beginGesture();
	knob.setValue(0.5);
	s.bridge.setSoundEditTarget(0); // the selection moves mid drag
	knob.setValue(0.4);
	s.bridge.setPreview(0); // a solo of the other sound
	s.blocks(40);
	knob.setValue(0.35);
	s.params.setBase(static_cast<clap_id>(ParamId::AEnable), 0.0); // and the stack drops to one sound held
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) == 1);
	knob.setValue(0.3);
	knob.endGesture();

	// EVERY STEP WENT TO B'S OFFSET: A has none, and the base is unchanged.
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.3 - static_cast<double>(base))).epsilon(1e-5));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == 0.0f);
	REQUIRE(lines.size() == 1);
	CHECK(lines[0].find("control=fmsrc_level") != std::string::npos);
	CHECK(lines[0].find("sound=2 ") != std::string::npos);
	CHECK(lines[0].find("to=offset why=ok rec=0 seat=") != std::string::npos);
}

TEST_CASE("scenes gesture: the log road is looked up when a line is written: a plugin that is gone is never called, and a later one logs to itself alone") {
	namespace fsrc = feathers::fx::fmsource;
	std::atomic<int> goneCalls { 0 };
	{
		SceneStand gone;
		rack::setSceneLog(&gone.bridge, [&goneCalls](const std::string&) { ++goneCalls; });
		// the first plugin goes with its registration removed, as the plugin's destructor does
		rack::setSceneLog(&gone.bridge, {});
	}
	SceneStand s;
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) { // the end lines; the begin lines have a case of their own
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, fmSourceKey("fmsrc_level"));
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setSoundEditTarget(1);
	knob.beginGesture();
	knob.setValue(0.3);
	knob.endGesture();
	CHECK(lines.size() == 1);
	CHECK(goneCalls.load() == 0);
	// A HOST THAT NEVER REGISTERED (or whose plugin is gone) logs nowhere, and nothing throws.
	rack::sayScene(&unset, "nobody");
	CHECK(lines.size() == 1);
}

TEST_CASE("scenes drag: a press, drags and a release delivered to FM oscillator A's Level knob itself, with the DAW holding the control and the host writing it mid drag, put every step in B's offset; the trace is printed per step") {
	namespace fsrc = feathers::fx::fmsource;
	namespace hs = feathers::hostslots;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, level);
	ui::Knob knob(ctl, "Level", nullptr);
	knob.setBounds(0.0f, 0.0f, 80.0f, ui::Knob::kDiameter + 30.0f);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	// THE DAW HOLDS IT: exposed, and the host has written it (Anchored). Another sound holds -0.7.
	std::string displaced;
	REQUIRE(s.lane->exposeToHost(s.source, level, &displaced));
	(void)s.bridge.serviceSlotRoads();
	(void)s.lane->service();
	s.blocks(4);
	const uint32_t slot = s.lane->hostSlotOf(s.source, level).slot;
	REQUIRE(slot != hs::kNoSlot);
	s.bridge.slotBus().onHostTouched(slot);
	s.bridge.slotBus().onHostValue(slot, static_cast<float>(s.lane->baseFieldAt(s.source, level)));
	(void)s.bridge.serviceSlotRoads();
	s.blocks(8);
	const float base = s.lane->baseFieldAt(s.source, level);
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 0, -0.7f));
	s.bridge.setSoundEditTarget(1);
	std::string trace;
	const auto step = [&](const char* what) {
		char line[200];
		std::snprintf(line, sizeof line, "%-8s state=%s base=%.4f offB=%.4f shown=%.4f\n", what, device::HostSlotStatus::State::Anchored == s.lane->hostSlotOf(s.source, level).state ? "anchored" : "other",
		              static_cast<double>(s.lane->baseFieldAt(s.source, level)), static_cast<double>(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1)),
		              static_cast<double>(s.lane->fieldAt(s.source, level)));
		trace += line;
	};
	const float cx = 40.0f, cy = ui::Knob::kDiameter * 0.5f;
	const double shownAtPress = s.lane->fieldAt(s.source, level);
	REQUIRE(shownAtPress > 0.95); // at the top: the drag below has room to go down and none to go up
	knob.processMouseDown(at(cx, cy));
	step("press");
	// THE FIRST HALF: DOWN (the level sits at the top, where a drag up would clamp and prove nothing), a tenth of the travel, one step at a time.
	for (int i = 1; i <= 3; ++i) {
		knob.processMouseDrag(at(cx, cy + ui::Knob::kDragRange * 0.1f * static_cast<float>(i)));
		step("drag");
		CHECK(s.lane->baseFieldAt(s.source, level) == base);
		CHECK(s.lane->fieldAt(s.source, level) == doctest::Approx(std::clamp(shownAtPress - 0.1 * i, 0.0, 1.0)).epsilon(1e-4));
	}
	// MID DRAG: the host writes the control, the selection moves to A and the stack drops a sound. None of it moves the gesture's destination.
	s.bridge.slotBus().onHostValue(slot, base);
	(void)s.bridge.serviceSlotRoads();
	s.bridge.setSoundEditTarget(0);
	s.params.setBase(static_cast<clap_id>(ParamId::AEnable), 0.0);
	s.blocks(30);
	step("host+sel");
	for (int i = 4; i <= 6; ++i) {
		knob.processMouseDrag(at(cx, cy + ui::Knob::kDragRange * 0.1f * static_cast<float>(i)));
		step("drag");
		CHECK(s.lane->baseFieldAt(s.source, level) == base);
		CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == -0.7f);
	}
	knob.processMouseUp(at(cx, cy + ui::Knob::kDragRange * 0.6f));
	step("release");
	MESSAGE(trace);
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(std::clamp(shownAtPress - 0.6, 0.0, 1.0) - static_cast<double>(base))).epsilon(1e-4));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == -0.7f);
}

namespace {
/// Every outbox event the plugin owes the host, as kinds.
std::vector<feathers::hostslots::SlotEventKind> outboxKinds(SceneStand& s) {
	std::vector<feathers::hostslots::SlotEventKind> kinds;
	s.bridge.slotOutbox().drain([&kinds](feathers::hostslots::SlotEventKind k, uint16_t, float) noexcept {
		kinds.push_back(k);
		return true;
	});
	return kinds;
}
} // namespace

TEST_CASE("scenes recording: a gesture that begins while the host records goes to the base and tells the host Begin, Value and End, and one that begins while it does not goes to the selected sound's offset and tells it nothing") {
	namespace fsrc = feathers::fx::fmsource;
	namespace hs = feathers::hostslots;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) { // the end lines; the begin lines have a case of their own
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	s.bridge.setSoundEditTarget(1);
	const float base = s.lane->baseFieldAt(s.source, level);
	// THE DAW HOLDS THE CONTROL (a slot to record into), so a gesture that is the host's has somewhere to go.
	std::string displaced;
	REQUIRE(s.lane->exposeToHost(s.source, level, &displaced));
	(void)s.bridge.serviceSlotRoads();
	(void)s.lane->service();
	s.blocks(4);
	// NOT RECORDING: B's offset takes it and the host hears nothing, by count.
	(void)outboxKinds(s);
	knob.beginGesture();
	knob.setValue(0.9);
	knob.setValue(0.8);
	knob.endGesture();
	CHECK(outboxKinds(s).empty());
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.8 - static_cast<double>(base))).epsilon(1e-5));
	REQUIRE(lines.size() == 1);
	CHECK(lines[0].find("to=offset why=ok rec=0") != std::string::npos);
	// RECORDING: the base takes it, for every sound, and the host hears Begin, Value and End.
	s.recording = true;
	knob.beginGesture();
	knob.setValue(0.7);
	knob.setValue(0.6);
	knob.endGesture();
	const std::vector<hs::SlotEventKind> kinds = outboxKinds(s);
	REQUIRE(kinds.size() >= 3);
	CHECK(kinds.front() == hs::SlotEventKind::Begin);
	CHECK(kinds.back() == hs::SlotEventKind::End);
	CHECK(std::count(kinds.begin(), kinds.end(), hs::SlotEventKind::Value) >= 1);
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.8f).epsilon(1e-5)); // the hand's 0.6 is B's value: the base is 0.6 less B's -0.2
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.8 - static_cast<double>(base))).epsilon(1e-5)); // kept
	CHECK(knob.value() == doctest::Approx(0.6).epsilon(1e-5)); // and the knob shows B's value after the gesture, as it did before it
	REQUIRE(lines.size() == 2);
	CHECK(lines[1].find("to=record-base why=recording rec=1") != std::string::npos);
}

TEST_CASE("scenes recording: the flag is read at a gesture's begin and held to its end, whichever way recording moves meanwhile, and the next gesture reads it afresh") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) { // the end lines; the begin lines have a case of their own
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	s.bridge.setSoundEditTarget(1);
	const float base = s.lane->baseFieldAt(s.source, level);
	// BEGINS NOT RECORDING, recording starts between two steps: every step is B's offset.
	knob.beginGesture();
	knob.setValue(0.8);
	s.recording = true;
	knob.setValue(0.6);
	CHECK(knob.value() == doctest::Approx(0.6).epsilon(1e-5)); // what the gesture shows is what it writes
	knob.endGesture();
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.6 - static_cast<double>(base))).epsilon(1e-5));
	// BEGINS RECORDING, recording stops between two steps: every step is the base.
	knob.beginGesture();
	knob.setValue(0.45);
	s.recording = false;
	knob.setValue(0.5);
	knob.endGesture();
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.9f).epsilon(1e-5)); // 0.5 less B's -0.4, whichever way the flag moved meanwhile
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.6 - static_cast<double>(base))).epsilon(1e-5)); // untouched
	REQUIRE(lines.size() == 2);
	CHECK(lines[0].find("to=offset why=ok rec=0") != std::string::npos);
	CHECK(lines[1].find("to=record-base why=recording rec=1") != std::string::npos);
}

TEST_CASE("scenes recording: a write with no gesture (a wheel step, a typed value) reads the flag at the write: recording sends it to the base, otherwise to the selected sound's offset") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	s.bridge.setSoundEditTarget(1);
	const float base = s.lane->baseFieldAt(s.source, level);
	s.recording = true;
	knob.setValue(0.5);
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.5f).epsilon(1e-5));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == 0.0f);
	s.recording = false;
	knob.setValue(0.4);
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.5f).epsilon(1e-5));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.4 - 0.5)).epsilon(1e-5));
	(void)base;
}

TEST_CASE("scenes recording, pinned at the bottom: with the selected sound sitting +0.5 above the base, a recorded drag to the bottom leaves the base exactly at the minimum and the offset untouched bit for bit, the knob stops at the sound's limit, and one step back up moves the base at once") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, level);
	ui::Knob knob(ctl, "Level", nullptr);
	knob.setBounds(0.0f, 0.0f, 80.0f, ui::Knob::kDiameter + 30.0f);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	s.bridge.setSoundEditTarget(1);
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 1, 0.5f));
	(void)s.lane->service();
	const float offsetBefore = s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1);
	s.recording = true;
	const float cx = 40.0f, cy = ui::Knob::kDiameter * 0.5f;
	CHECK(ctl.value() == doctest::Approx(1.0).epsilon(1e-6)); // base 1.0 + 0.5, clamped: the knob shows the sound's value before the gesture, recording or not
	knob.processMouseDown(at(cx, cy));
	knob.processMouseDrag(at(cx, cy + 56.0f)); // down 0.4: the sound's value 0.6, base 0.1
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.1f).epsilon(1e-5));
	CHECK(ctl.value() == doctest::Approx(0.6).epsilon(1e-5));
	knob.processMouseDrag(at(cx, cy + 126.0f)); // down 0.9: the hand wants 0.1, the base cannot go below 0
	CHECK(s.lane->baseFieldAt(s.source, level) == 0.0f); // exactly the minimum
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == offsetBefore); // never rewritten
	CHECK(ctl.value() == doctest::Approx(0.5).epsilon(1e-6)); // min + offset: the sound's limit
	REQUIRE(ctl.pinnedLimit().has_value());
	CHECK(*ctl.pinnedLimit() == doctest::Approx(0.5).epsilon(1e-6));
	REQUIRE(ctl.tooltipOverride() != nullptr);
	CHECK(std::string(ctl.tooltipOverride()).find("The recorded value is at its end; this sound sits +0.5 above it.") != std::string::npos);
	knob.processMouseDrag(at(cx, cy + 112.0f)); // ONE STEP BACK UP (a tenth of the travel): the value moves at once
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.1f).epsilon(1e-5));
	CHECK(ctl.value() == doctest::Approx(0.6).epsilon(1e-5));
	CHECK_FALSE(ctl.pinnedLimit().has_value());
	knob.processMouseUp(at(cx, cy + 112.0f));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == offsetBefore);
	CHECK(ctl.value() == doctest::Approx(0.6).epsilon(1e-5)); // and it still shows B's value after the gesture
}

TEST_CASE("scenes recording, pinned at the top: with the selected sound sitting 0.5 below the base, a recorded drag to the top leaves the base exactly at the maximum and the offset untouched bit for bit, and one step back down moves the base at once") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, level);
	ui::Knob knob(ctl, "Level", nullptr);
	knob.setBounds(0.0f, 0.0f, 80.0f, ui::Knob::kDiameter + 30.0f);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setSoundEditTarget(1);
	s.lane->setFieldBase(s.source, level, 0.0f); // the DAW's base at the bottom
	REQUIRE(s.lane->sceneOwner().setOffset(s.source, "fmsrc_level", 1, -0.5f));
	(void)s.lane->service();
	const float offsetBefore = s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1);
	s.recording = true;
	const float cx = 40.0f, cy = ui::Knob::kDiameter * 0.5f;
	CHECK(std::abs(ctl.value()) < 1e-6); // base 0 - 0.5, clamped
	knob.processMouseDown(at(cx, cy));
	knob.processMouseDrag(at(cx, cy - 126.0f)); // up 0.9: the hand wants 0.9, the base cannot pass 1
	CHECK(s.lane->baseFieldAt(s.source, level) == 1.0f); // exactly the maximum
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == offsetBefore);
	CHECK(ctl.value() == doctest::Approx(0.5).epsilon(1e-6)); // max + offset
	REQUIRE(ctl.pinnedLimit().has_value());
	REQUIRE(ctl.tooltipOverride() != nullptr);
	CHECK(std::string(ctl.tooltipOverride()).find("this sound sits -0.5 below it.") != std::string::npos);
	knob.processMouseDrag(at(cx, cy - 112.0f)); // one step back down: at once
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.9f).epsilon(1e-5));
	CHECK(ctl.value() == doctest::Approx(0.4).epsilon(1e-5));
	knob.processMouseUp(at(cx, cy - 112.0f));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == offsetBefore);
}

TEST_CASE("scenes log: a scene-begin line at a gesture's begin says what was decided, the scene-edit line gains the winner, the edited sound's weight and whether it was pinned, and a latch opened over one still open is said") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	const size_t phase = fmSourceKey("fmsrc_phase");
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) { lines.push_back(line); });
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	ui::DeviceControl other(*s.lane, s.source, fsrc::kDescriptor, phase);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	s.bridge.setSoundEditTarget(1);
	const SoundWeights w = s.bridge.soundWeights();
	REQUIRE(w.at(0) > w.at(1)); // the puck on A: A wins
	// A GESTURE NOT RECORDING: a begin line, and an end line with the winner (sound 1), B's weight and pinned=0.
	knob.beginGesture();
	REQUIRE(lines.size() == 1);
	CHECK(lines[0] == "scene-begin device=fmsrc control=fmsrc_level sound=2 held=2 to=offset why=ok rec=0");
	knob.setValue(0.5);
	knob.endGesture();
	REQUIRE(lines.size() == 2);
	char want[160];
	std::snprintf(want, sizeof want, "winner=1 weight=%.3f pinned=0 writes=1", w.at(1));
	CHECK(lines[1].find("scene-edit device=fmsrc control=fmsrc_level sound=2 held=2 to=offset why=ok rec=0 seat=") == 0);
	CHECK(lines[1].find(want) != std::string::npos);
	// A RECORDED GESTURE: record-base, and pinned=1 when the base had to clamp (B holds -0.5 over a base of 1.0, so a hand at 1.0 would want base 1.5).
	s.recording = true;
	knob.beginGesture();
	REQUIRE(lines.size() == 3);
	CHECK(lines[2] == "scene-begin device=fmsrc control=fmsrc_level sound=2 held=2 to=record-base why=recording rec=1");
	knob.setValue(1.0);
	knob.endGesture();
	REQUIRE(lines.size() == 4);
	CHECK(lines[3].find("to=record-base why=recording rec=1") != std::string::npos);
	CHECK(lines[3].find("pinned=1 writes=1") != std::string::npos);
	// A LATCH OPENED OVER ONE STILL OPEN.
	s.recording = false;
	knob.beginGesture();
	other.beginGesture();
	std::vector<std::string> nested;
	for (const std::string& l : lines) {
		if (l.rfind("scene-latch-nested", 0) == 0) {
			nested.push_back(l);
		}
	}
	REQUIRE(nested.size() == 1);
	CHECK(nested[0].find("old_control=fmsrc_level old_writes=0 new_device=") != std::string::npos);
	CHECK(nested[0].find("new_control=fmsrc_phase") != std::string::npos);
	other.endGesture();
	knob.endGesture();
}

TEST_CASE("scenes gesture: a press that finds a gesture still open (a mouse-up that never arrived) ends it with its line and begins a fresh one that reads the selection of THIS press, so a second drag writes the newly selected sound's offset and leaves the first sound's where it was") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) {
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, level);
	ui::Knob knob(ctl, "Level", nullptr);
	knob.setBounds(0.0f, 0.0f, 80.0f, ui::Knob::kDiameter + 30.0f);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	const float cx = 40.0f, cy = ui::Knob::kDiameter * 0.5f;
	const auto offsetOf = [&](size_t sound) { return s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", sound); };
	s.bridge.setSoundEditTarget(1);
	knob.processMouseDown(at(cx, cy));
	knob.processMouseDrag(at(cx, cy + 28.0f)); // down 0.2: B's value 0.8, offset -0.2
	// (the mouse-up never arrives; the selection moves to A)
	REQUIRE(lines.empty());
	const float offsetB = offsetOf(1);
	CHECK(offsetB == doctest::Approx(-0.2f).epsilon(1e-5));
	s.bridge.setSoundEditTarget(0);
	knob.processMouseDown(at(cx, cy)); // THE SECOND PRESS: the stale gesture ends here, with its line
	REQUIRE(lines.size() == 1);
	CHECK(lines[0].find("sound=2 ") != std::string::npos);
	CHECK(lines[0].find("to=offset why=ok") != std::string::npos);
	knob.processMouseDrag(at(cx, cy + 56.0f)); // down 0.4 from A's value (1.0): A's offset -0.4
	knob.processMouseUp(at(cx, cy + 56.0f));
	REQUIRE(lines.size() == 2);
	CHECK(lines[1].find("sound=1 ") != std::string::npos);
	CHECK(offsetOf(0) == doctest::Approx(-0.4f).epsilon(1e-5)); // the selected sound's
	CHECK(offsetOf(1) == offsetB); // and B's stayed where the first gesture left it
}

TEST_CASE("scenes gesture: a value box left mid drag (no mouse-up) ends that drag with its line at the next press, and the new drag writes the sound selected then") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t coarse = fmSourceKey("fmsrc_coarse");
	std::vector<std::string> lines;
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) {
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, coarse);
	ui::ValueBox box(ctl, "Coarse");
	box.setBounds(0.0f, 0.0f, 90.0f, 26.0f);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	const auto offsetOf = [&](size_t sound) { return s.lane->sceneTable().offsetOf(s.source, "fmsrc_coarse", sound); };
	s.bridge.setSoundEditTarget(1);
	box.processMouseDown(at(45.0f, 13.0f));
	box.processMouseDrag(at(45.0f, -27.0f));
	REQUIRE(lines.empty());
	const float offsetB = offsetOf(1);
	REQUIRE(offsetB != 0.0f);
	s.bridge.setSoundEditTarget(0);
	box.processMouseDown(at(45.0f, 13.0f)); // the second press ends the stale drag here
	REQUIRE(lines.size() == 1);
	CHECK(lines[0].find("sound=2 ") != std::string::npos);
	box.processMouseDrag(at(45.0f, -27.0f));
	box.processMouseUp(at(45.0f, -27.0f));
	REQUIRE(lines.size() == 2);
	CHECK(lines[1].find("sound=1 ") != std::string::npos);
	CHECK(offsetOf(0) != 0.0f);
	CHECK(offsetOf(1) == offsetB);
}

TEST_CASE("scenes gesture: with one sound held a drag writes the base and its line says why; a solo of two held sounds does not; a one-shot write needs no gesture") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	std::vector<std::string> lines;
	// THE ROAD THE PLUGIN USES: its log is found by the bridge pointer the lane's gate carries, so the FM Rack's own cards reach it.
	rack::setSceneLog(&s.bridge, [&](const std::string& line) {
		if (line.rfind("scene-edit", 0) == 0) { // the end lines; the begin lines have a case of their own
			lines.push_back(line);
		}
	});
	struct Unset {
		const void* host;
		~Unset() { rack::setSceneLog(host, {}); }
	} unset { &s.bridge };
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setSoundEditTarget(1);
	// A SOLO OF ONE OF TWO HELD SOUNDS: the edit still goes to the selected sound's offset (solo exists to hear it).
	s.bridge.setPreview(1);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) == 1);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) >= 2);
	const float base = s.lane->baseFieldAt(s.source, level);
	knob.beginGesture();
	knob.setValue(0.2);
	knob.endGesture();
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(knob.value() == doctest::Approx(0.2).epsilon(1e-5)); // the knob shows base + B's offset
	(void)s.lane->service();
	s.blocks(40);
	CHECK(s.lane->modulatedFieldAt(s.source, level) == doctest::Approx(0.2).epsilon(1e-4)); // and B alone plays it
	REQUIRE(lines.size() == 1);
	CHECK(lines[0].find("to=offset why=ok") != std::string::npos);
	// ONE SOUND HELD: the base.
	s.bridge.clearPreview();
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 0.0);
	s.bridge.setSoundEditTarget(0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().held) == 1);
	knob.beginGesture();
	knob.setValue(0.4);
	knob.endGesture();
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.4).epsilon(1e-5));
	REQUIRE(lines.size() == 2);
	CHECK(lines[1].find("to=base why=one-sound") != std::string::npos);
	knob.setValue(0.6); // no gesture: no line
	CHECK(lines.size() == 2);
}

TEST_CASE("scenes host: the host moving the base under held offsets steps nothing but the base: every sound moves together, and the offsets stay") {
	namespace hs = feathers::hostslots;
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	s.block();
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.5);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const auto offsetOf = [&](size_t sound) { return s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", sound); };
	const auto resolved = [&] { return static_cast<double>(s.bridge.rootModulatedFieldAt(master)); };
	host.setField(s.root, master, 0.5f);
	REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 0, 0.1f));
	REQUIRE(s.synth.sceneOwner().setOffset(s.root, "fmrack_master", 1, -0.2f));
	s.bridge.setSoundEditTarget(1);
	s.blocks(10);
	const SoundWeights w = s.synth.soundWeights();
	REQUIRE(w.at(0) > 0.2);
	REQUIRE(w.at(1) > 0.2);
	const double r0 = resolved();
	CHECK(r0 == doctest::Approx(0.5 + w.at(0) * 0.1 - w.at(1) * 0.2).epsilon(1e-3));
	// PINNED: nothing steps.
	std::string displaced;
	REQUIRE(host.exposeToHost(s.root, master, &displaced));
	(void)s.bridge.serviceSlotRoads();
	s.blocks(6);
	CHECK(resolved() == doctest::Approx(r0).epsilon(1e-5));
	// THE HOST WRITES THE SLOT: the resolved value moves by the base's move alone, the offsets still blend, and the knob shows base + B's offset.
	const uint32_t slot = s.bridge.hostSlotStatusOf(s.root, master).slot;
	REQUIRE(slot != hs::kNoSlot);
	s.bridge.slotBus().onHostTouched(slot);
	s.bridge.slotBus().onHostValue(slot, 0.7f);
	(void)s.bridge.serviceSlotRoads();
	s.blocks(8);
	(void)s.bridge.serviceSlotRoads();
	CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.7f).epsilon(1e-5));
	CHECK(resolved() - r0 == doctest::Approx(0.7 - 0.5).epsilon(1e-4));
	CHECK(resolved() == doctest::Approx(0.7 + w.at(0) * 0.1 - w.at(1) * 0.2).epsilon(1e-3));
	CHECK(offsetOf(0) == 0.1f);
	CHECK(offsetOf(1) == -0.2f);
	CHECK(host.fieldAt(s.root, master) == doctest::Approx(0.7 - 0.2).epsilon(1e-5));
	// A HAND'S EDIT NOW: B's offset is the hand's value less the base, the base stays the DAW's.
	ui::DeviceControl card(host, s.root, fr::kDescriptor, master);
	card.beginGesture();
	card.setValue(0.6);
	card.endGesture();
	CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.7f).epsilon(1e-5));
	CHECK(offsetOf(1) == doctest::Approx(-0.1f).epsilon(1e-5));
	CHECK(offsetOf(0) == 0.1f);
	// AND THE NEXT BLOCK'S DRAIN DOES NOT HAND THE BASE BACK: the host's last value is the base it already is.
	s.blocks(8);
	CHECK(host.baseFieldAt(s.root, master) == doctest::Approx(0.7f).epsilon(1e-5));
	CHECK(offsetOf(1) == doctest::Approx(-0.1f).epsilon(1e-5));
}

TEST_CASE("weights make sounds differ: with scenes off, a sound's weight armed from the Engine rail's arrow and a drag on a lane control's knob make a route, and the control resolves base + weight x amount at two puck positions") {
	feathers::rack::ScenesOnForTest off(false);
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::ModState outer;
	ui::ModState inner;
	inner.setParent(&outer);
	ui::EditHistory history;
	ui::SourceGrid grid(s.bridge, outer, nullptr);
	grid.setBounds(0.0f, 0.0f, 260.0f, 80.0f);
	const size_t k = 1; // sound B's weight
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	// THE ARROW (the grid's own press), then the knob on the lane control: a press seeds the route and a drag sets its amount.
	const visage::Bounds cell = grid.cellBounds(k);
	grid.processMouseDown(at(cell.x() + 6.0f, cell.y() + cell.height() * 0.5f));
	REQUIRE(outer.armed());
	REQUIRE(outer.source() == ui::weightSourceAt(k));
	ui::DeviceControl ctl(*s.lane, s.source, fsrc::kDescriptor, level, &inner, &history);
	ui::Knob knob(ctl, "Level", nullptr);
	knob.setBounds(0.0f, 0.0f, 80.0f, ui::Knob::kDiameter + 30.0f);
	REQUIRE(ctl.display().routable);
	s.lane->setFieldBase(s.source, level, 0.4f);
	REQUIRE(ctl.display().amount == 0.0f);
	const float cx = 40.0f, cy = ui::Knob::kDiameter * 0.5f;
	knob.processMouseDown(at(cx, cy)); // the press seeds the amount
	knob.processMouseDrag(at(cx, cy - 14.0f)); // up a tenth of the travel: the amount grows by a fifth
	knob.processMouseUp(at(cx, cy - 14.0f));
	const double amount = static_cast<double>(ctl.display().amount);
	CHECK(amount > 0.4); // the route exists and the drag moved it past the seed
	CHECK(s.lane->routeAmount(inner.source(), feathers::backplane::Destination::control(s.source, level)) == doctest::Approx(static_cast<float>(amount)).epsilon(1e-6));
	CHECK(s.lane->baseFieldAt(s.source, level) == doctest::Approx(0.4f).epsilon(1e-6)); // the base was not touched by the route drag
	(void)s.lane->service();
	for (const double puck : { 0.0, 1.0 }) {
		s.params.setBase(static_cast<clap_id>(ParamId::Path), puck);
		s.blocks(60);
		const double w = s.synth.soundWeights().at(k);
		const double restated = std::clamp(0.4 + w * amount * 1.0, 0.0, 1.0); // base + weight x amount x span (Level's range is 0..1)
		CAPTURE(puck);
		CHECK(static_cast<double>(s.lane->modulatedFieldAt(s.source, level)) == doctest::Approx(restated).epsilon(1e-4));
	}
	// AND THE TWO PUCK POSITIONS DIFFER: it is the weight that moves the sound.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(60);
	const double atA = s.lane->modulatedFieldAt(s.source, level);
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 1.0);
	s.blocks(60);
	CHECK(s.lane->modulatedFieldAt(s.source, level) > atA + 0.1);
}

TEST_CASE("scenes, a reported repro: B is selected, a hand turns FM oscillator A's Level the way a knob does (touch, gesture, the host's service beats in between), and B holds the edit: the base is unchanged, the puck on A plays the old value, the puck on B the new one, and solo B plays the new one") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	const size_t level = fmSourceKey("fmsrc_level");
	ui::DeviceControl knob(*s.lane, s.source, fsrc::kDescriptor, level); // the card's control over the lane's host, as the FM card builds it
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	const float base = s.lane->baseFieldAt(s.source, level);
	REQUIRE(base > 0.6f);
	s.bridge.setSoundEditTarget(1); // the selected card is sound B

	// A DRAG: several turns, each a touch, a gesture and a value; the editor's beat (the slot service, the lane's, a block) runs between them.
	for (const double v : { 0.8, 0.5, 0.3 }) {
		knob.beginGesture();
		knob.setValue(v);
		knob.endGesture();
		(void)s.bridge.serviceSlotRoads();
		(void)s.lane->service();
		s.blocks(2);
	}
	// B HOLDS THE EDIT; THE BASE IS UNCHANGED.
	CHECK(s.lane->baseFieldAt(s.source, level) == base);
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 1) == doctest::Approx(static_cast<float>(0.3 - static_cast<double>(base))).epsilon(1e-5));
	CHECK(s.lane->sceneTable().offsetOf(s.source, "fmsrc_level", 0) == 0.0f);
	CHECK(knob.value() == doctest::Approx(0.3).epsilon(1e-5));
	// THE PUCK ON A: the old value. ON B: the new one.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(0) > 0.99);
	CHECK(s.lane->modulatedFieldAt(s.source, level) == doctest::Approx(base).epsilon(1e-4));
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 1.0);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(1) > 0.99);
	CHECK(s.lane->modulatedFieldAt(s.source, level) == doctest::Approx(0.3).epsilon(1e-4));
	// SOLO B with the puck back on A: the sound held alone is B, and it plays the new value.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setPreview(1);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(1) > 0.99);
	CHECK(s.lane->modulatedFieldAt(s.source, level) == doctest::Approx(0.3).epsilon(1e-4));
}

TEST_CASE("scenes widgets: the inaudible hint shows on a root card and on a lane card alike while the edited sound is off or at no weight, and nowhere at one live sound; it never gates the write") {
	namespace fsrc = feathers::fx::fmsource;
	SceneStand s;
	BridgeDeviceHost host { s.bridge };
	const size_t master = static_cast<size_t>(fr::Param::Master);
	ui::DeviceControl rootCard(host, s.root, fr::kDescriptor, master);
	ui::DeviceControl laneCard(*s.lane, s.source, fsrc::kDescriptor, fmSourceKey("fmsrc_level"));
	s.block();
	REQUIRE(std::popcount(s.bridge.soundWeights().live) >= 2);
	s.bridge.setSoundEditTarget(1);
	// THE PUCK ON SOUND A: B is live and carries no weight. Both cards hint, and the tooltip says how to hear it.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(1) <= feathers::ParamBridge::kInaudibleWeight);
	CHECK(rootCard.inaudibleHint());
	CHECK(laneCard.inaudibleHint());
	REQUIRE(rootCard.tooltipOverride() != nullptr);
	CHECK(std::string(rootCard.tooltipOverride()).find("Solo it with S") != std::string::npos);
	// THE WRITE IS NOT GATED: the edit still lands as B's offset.
	rootCard.beginGesture();
	rootCard.setValue(0.4);
	rootCard.endGesture();
	CHECK(s.bridge.fxBodies().scenes().offsetOf(s.root, "fmrack_master", 1) != 0.0f);
	// THE PUCK BETWEEN THE SOUNDS: B carries weight, no hint on either.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.5);
	s.blocks(40);
	REQUIRE(s.synth.soundWeights().at(1) > 0.1);
	CHECK_FALSE(rootCard.inaudibleHint());
	CHECK_FALSE(laneCard.inaudibleHint());
	REQUIRE(laneCard.tooltipOverride() != nullptr); // the per-sound control says how to record it into the DAW, and no more
	CHECK(std::string(laneCard.tooltipOverride()).find("Solo it with S") == std::string::npos);
	CHECK(std::string(laneCard.tooltipOverride()).find("make it Shared") != std::string::npos);
	// THE EDITED SOUND IS A, WHICH WEIGHS 1 AT PATH 0: no hint.
	s.params.setBase(static_cast<clap_id>(ParamId::Path), 0.0);
	s.blocks(40);
	s.bridge.setSoundEditTarget(0);
	CHECK_FALSE(rootCard.inaudibleHint());
	CHECK_FALSE(laneCard.inaudibleHint());
	// ONE LIVE SOUND (B off): an edit writes the base, so there is nothing to hint about, whichever sound is named.
	s.bridge.setSoundEditTarget(1);
	s.params.setBase(static_cast<clap_id>(ParamId::BEnable), 0.0);
	s.blocks(8);
	REQUIRE(std::popcount(s.bridge.soundWeights().live) == 1);
	CHECK_FALSE(rootCard.inaudibleHint());
	CHECK_FALSE(laneCard.inaudibleHint());
}
