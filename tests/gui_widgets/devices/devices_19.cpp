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
 *
 * --- Additional terms under GNU GPL version 3 section 7 ---
 * This file requires preservation of the above copyright notice and author attribution
 * in all copies or substantial portions of this file.
 */

// PIECE 19 OF 19 of the devices suite: the hosted Plugin's card. See devices_common.h.
//
// THE CARD IS DRIVEN OVER A REAL INSTANCE of the device (its own ops tables, a probe plugin from tests/fixtures/clap_probe), filed as the host files a running one
// (`ContainerBodies::attach`), because the fixture's bridge has no engine to build one. The device is registered by diagnostic builds only, so the cases stand aside in
// any other (the registry case in test_device_browser holds that).

#include "devices/devices_common.h"

#include "clap_probe/probe_ext.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/plugin_card.h"
#include "plugin/ui/hosted_window.h"
#include "plugin/ui/window_kind.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <thread>
#include <chrono>

namespace {

namespace pl = feathers::fx::plugin;
namespace probe = feathers::test::probe;

/// A RUNNING INSTANCE OF THE DEVICE, built the way the engine builds one (construct, prepare) and loaded from a body.
struct PluginInstance {
	void* storage = nullptr;
	PluginInstance() {
		const feathers::device::AudioOps& ops = pl::kAudioOps;
		storage = ::operator new(ops.stateBytes, std::align_val_t(ops.stateAlign));
		ops.construct(storage);
		ops.prepare(storage, 48000.0, 4096);
	}
	~PluginInstance() {
		pl::kAudioOps.destruct(storage);
		::operator delete(storage, std::align_val_t(pl::kAudioOps.stateAlign));
	}
	PluginInstance(const PluginInstance&) = delete;
	PluginInstance& operator=(const PluginInstance&) = delete;

	/// A BODY NAMING THE PROBE WITH ITS GAIN AND MODE BOUND.
	void loadProbeBody(const char* savedPath = "(saved path)") {
		pl::Body body;
		body.format = pl::kFormatClap;
		body.id = probe::kPluginId;
		body.path = savedPath;
		pl::Binding gain;
		gain.id = probe::kGainParamId;
		gain.name = "Gain";
		gain.min = probe::kGainMin;
		gain.max = probe::kGainMax;
		pl::Binding mode;
		mode.id = probe::kModeParamId;
		mode.name = "Mode";
		mode.max = probe::kModeMax;
		mode.stepped = true;
		body.bindings = { gain, mode };
		std::vector<uint8_t> bytes;
		REQUIRE(pl::encodeBody(body, &bytes));
		REQUIRE(pl::kBodyOps.loadState(storage, bytes.data(), bytes.size()));
	}
};

/// WHETHER THIS BUILD REGISTERS THE DEVICE (diagnostic builds do), asked of the registry itself.
bool registered() {
	for (const feathers::device::Descriptor& d : feathers::kDevices) {
		if (feathers::device::sameTag(d.traits.tag, pl::kTraits.tag)) {
			return true;
		}
	}
	return false;
}

void setGuest(const char* path) {
	// THE ENVIRONMENT NAMES THE FILE ONLY WHERE THE BUILD ALLOWS IT (a release build does not): these cases need the one road a diagnostic build has.
	pl::setEnvOverrideAllowed(true);
	feathers::hosting::setHostingEnabled(true); // off by default in the product
	if (path == nullptr) {
		unsetenv(pl::kPathVariable);
	}
	else {
		setenv(pl::kPathVariable, path, 1);
	}
}

/// THE CARD OVER A RUNNING INSTANCE, or null when this build does not register the device (a release build).
struct PluginCardRig {
	std::unique_ptr<DynCardFixture<ui::PluginCard>> d;
	/// BUILT AFTER THE ENVIRONMENT IS SET: the device opens its plugin in `prepare`.
	std::unique_ptr<PluginInstance> inst;

	PluginCardRig(const char* guestPath, bool probeBody) {
		setGuest(guestPath);
		if (!registered()) {
			return;
		}
		inst = std::make_unique<PluginInstance>();
		if (probeBody) {
			inst->loadProbeBody();
		}
		d = std::make_unique<DynCardFixture<ui::PluginCard>>(pl::kTraits.tag);
		d->f.bridge.fxBodies().attach(d->device, inst->storage);
		(void)d->card->updateContent();
	}
	~PluginCardRig() {
		if (d != nullptr) {
			d->f.bridge.fxBodies().detach(d->device);
		}
	}
	explicit operator bool() const { return d != nullptr; }
};

} // namespace

namespace {

/// A HOST'S ANSWERS FOR A CARD OVER AN INSTANCE NO CHAIN HOLDS: own-field writes into the fixture's bridge (the row's mirrors, which a route and a host slot are judged
/// from), and what stands on a control where `standing` says.
struct CardServices {
	DynCardFixture<ui::PluginCard>* fixture = nullptr;
	uint32_t standing = 0;
	/// A bit per bank control a route stands on.
	uint32_t routed = 0;
	void give(void* storage) {
		feathers::device::LeafServices s;
		s.host = this;
		s.setOwnField = [](void* host, feathers::DeviceInstanceId, size_t control, float value) { static_cast<CardServices*>(host)->fixture->set(control, value); };
		s.controlUse = [](void* host, feathers::DeviceInstanceId, size_t control) {
			const auto* self = static_cast<CardServices*>(host);
			const size_t bit = control - pl::kFirstBank;
			return (((self->standing >> bit) & 1u) != 0u ? feathers::device::kControlHostPinned : 0u)
			       | (((self->routed >> bit) & 1u) != 0u ? feathers::device::kControlRouted : 0u);
		};
		pl::kAudioOps.setHost(storage, s);
	}
};

/// ONE BLOCK AND THE DEVICE'S BEAT, as a host's loop runs them.
void runPlugin(void* storage) {
	std::array<float, 64> left {};
	std::array<float, 64> right {};
	pl::kAudioOps.processStereo(storage, left.data(), right.data(), 64);
	pl::kAudioOps.service(storage);
}

const clap_plugin* rawPlugin(void* storage) {
	const auto* guest = dynamic_cast<const feathers::hosting::ClapGuest*>(pl::hostedForTest(storage));
	REQUIRE(guest != nullptr);
	return guest->raw();
}

const probe::Extension& probeOf(void* storage) {
	const clap_plugin* p = rawPlugin(storage);
	const auto* ext = static_cast<const probe::Extension*>(p->get_extension(p, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	return *ext;
}

/// THE CARD IN A LANE THAT RUNS DOWN, restated: a head of 24 and 4, a line of status where there is one (14 and 6; a notice's room is the caller's to add),
/// the pinned row, 12 under it, up to five rows 6 apart (or the one line saying nothing is in use), 6 under them, and the outputs' strip.
float fittedCard(const ui::PluginCard& card, size_t rows, bool emptyLine) {
	constexpr float kRow = ui::KnobList::kRowHeight;
	const auto shown = static_cast<float>(std::min<size_t>(rows, 5));
	const float list = rows > 0 ? shown * kRow + (shown - 1.0f) * 6.0f : emptyLine ? kRow : 0.0f;
	const float status = card.noticeShown().empty() && !card.statusShown().empty() ? 14.0f + 6.0f : 0.0f;
	return 28.0f + status + kRow + 12.0f + list + 6.0f + card.outputStripHeightAt(static_cast<float>(card.width()));
}

} // namespace

TEST_CASE("the Plugin card is a pinned row over a list of every parameter in a card as tall as its rows") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	CHECK(card->nameShown() == "Feathers Test Probe");
	CHECK(card->headName() == "Feathers Test Probe");
#if defined(__linux__)
	CHECK(card->openButtonShown()); // the probe's editor is an X11 one: only the Linux probe has any
#endif
	CHECK(card->laneHeightAt(static_cast<float>(card->width())) == fittedCard(*card, 2, false));
	// EVERY PARAMETER THE PROBE DECLARES, in its order, nothing bound: the name over the plugin's own words for the value.
	ui::KnobList& list = card->listForTest();
	REQUIRE(list.rowFor(0) != nullptr);
	REQUIRE(list.rowFor(1) != nullptr);
	CHECK(std::string(list.rowFor(0)->label()) == "Gain");
	CHECK(std::string(list.rowFor(1)->label()) == "Mode");
	CHECK(list.controlFor(0)->text() == "0.500");
	CHECK(list.controlFor(0)->value() == doctest::Approx(0.25));
	CHECK(list.rowWidgets() == 2);
	CHECK(list.rowFor(0)->labelPlacement() == ui::Knob::LabelPlacement::Right);
	// NOTHING TOUCHED: no pinned row, and no status line taking its room.
	CHECK(card->pinnedForTest() == nullptr);
#if defined(__linux__) // elsewhere the probe has no editor, and the status line says so
	CHECK(card->statusShown().empty());
	CHECK(card->pinnedTop() == 28.0f); // a card's head of 24, and 4
#endif
	CHECK(list.y() > card->pinnedTop() + ui::KnobList::kRowHeight);
}

TEST_CASE("a Plugin card over thousands of parameters keeps widgets only for the rows in view and scrolls to the rest") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto extra = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(extra != nullptr);
	constexpr uint32_t kExtra = 3000;
	extra(kExtra);
	{
		PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
		REQUIRE(r);
		ui::PluginCard* card = r.d->card;
		ui::KnobList& list = card->listForTest();
		// THE PROBE'S DECLARATION RESTATED: the two, and of the further ones all but the hidden (i % 10 == 3) and the not automatable (i % 10 == 5).
		size_t listed = 2;
		for (uint32_t i = 0; i < kExtra; ++i) {
			listed += i % 10 != 3 && i % 10 != 5 ? 1 : 0;
		}
		REQUIRE(listed == 2402);
		CHECK(pl::paramCount(r.inst->storage) == listed);
		// THE CARD AT THE HEIGHT A LANE THAT RUNS DOWN GIVES IT: five rows.
		card->setBounds(0, 0, card->width(), card->laneExtent(static_cast<float>(card->width())));
		(void)card->updateContent();
		CHECK(std::string(list.rowFor(2)->label()) == "Extra 0");
		CHECK(list.rowFor(5) == nullptr);
		list.scrollTo(ui::KnobList::kPitch);
		REQUIRE(list.rowFor(5) != nullptr);
		CHECK(std::string(list.rowFor(5)->label()) == "Extra 4"); // 3 is hidden
		const auto inView = static_cast<size_t>(std::ceil(static_cast<float>(list.height()) / ui::KnobList::kPitch));
		CHECK(list.rowWidgets() <= inView + 1);
		CHECK(list.rowWidgets() >= 5);
		CHECK(list.contentHeight() == static_cast<float>(listed) * ui::KnobList::kPitch - ui::KnobList::kRowGap);
		list.scrollTo(list.contentHeight());
		CHECK(list.scrollOffset() == list.contentHeight() - static_cast<float>(list.height()));
		REQUIRE(list.rowFor(listed - 1) != nullptr);
		CHECK(std::string(list.rowFor(listed - 1)->label()) == "Extra 2999");
		CHECK(list.rowFor(0) == nullptr);
		CHECK(list.rowWidgets() <= inView + 1);
	}
	extra(0);
}

TEST_CASE("a touch pins the parameter above the list and leaves the list where it is") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	card->setBounds(0, 0, card->width(), 110); // short, so that two rows scroll
	card->listForTest().scrollTo(8.0f);
	const float where = card->listForTest().scrollOffset();
	REQUIRE(where > 0.0f);
	// IN THE PLUGIN'S EDITOR: a gesture on the Mode.
	probeOf(storage).emitGesture(rawPlugin(storage), probe::kModeParamId, true);
	runPlugin(storage);
	(void)card->updateContent();
	REQUIRE(card->pinnedForTest() != nullptr);
	CHECK(std::string(card->pinnedForTest()->label()) == "Mode");
	CHECK(card->listForTest().scrollOffset() == where);
	// A HAND IN THE LIST moves the pin too.
	card->listForTest().scrollTo(0.0f);
	card->listForTest().controlFor(0)->beginGesture();
	card->listForTest().controlFor(0)->endGesture();
	(void)card->updateContent();
	CHECK(std::string(card->pinnedForTest()->label()) == "Gain");
}

TEST_CASE("a drag on a row nothing stands on sets the plugin's parameter and takes no bank control") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	device::Modulatable* gain = card->listForTest().controlFor(0);
	REQUIRE(gain != nullptr);
	gain->beginGesture();
	gain->setValue(0.75);
	gain->endGesture();
	CHECK(gain->value() == doctest::Approx(0.75));
	runPlugin(storage);
	probe::Report rep;
	probeOf(storage).report(rawPlugin(storage), &rep);
	CHECK(rep.gain == doctest::Approx(0.75 * (probe::kGainMax - probe::kGainMin)));
	CHECK(pl::statusForTest(storage).boundCount == 0);
	CHECK(gain->text() == "1.500");
}

TEST_CASE("a route dragged onto a Plugin card row takes a bank control and the row is that control from then on") {
	ui::ModState mod; // declared first: the rig's card watches it, so it must outlive the rig
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	CardServices services { r.d.get(), 0 };
	services.give(storage);
	card->setModulation(&mod, nullptr);
	(void)mod.arm(true);
	(void)card->updateContent();
	device::Modulatable* gain = card->listForTest().controlFor(0);
	// THE ROW GLOWS FOR THE ARMED SOURCE before it has any control.
	const device::ModDisplay before = gain->display();
	CHECK(before.isDestination);
	CHECK(before.armed);
	CHECK(before.routable);
	CHECK(pl::statusForTest(storage).boundCount == 0);
	CHECK(card->listForTest().controlFor(1)->display().isDestination); // the Mode, automatable and not flagged: reached by its value
	gain->beginAmountGesture();
	gain->setAmount(0.5f);
	gain->endAmountGesture();
	CHECK(pl::controlOf(storage, probe::kGainParamId) == 0);
	CHECK(r.d->f.deviceHost.routeAmount(mod.source(), backplane::Destination::control(r.d->device, pl::kFirstBank)) == 0.5f);
	CHECK(gain->amountFor(mod.source()) == 0.5f);
	(void)mod.arm(false);
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("a Plugin card row whose parameter stops taking modulation under a route says unavailable with no glow and no ring until it takes it again") {
	ui::ModState mod; // declared first: the rig's card watches it, so it must outlive the rig
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	CardServices services { r.d.get(), 0 };
	services.give(storage);
	card->setModulation(&mod, nullptr);
	(void)mod.arm(true);
	(void)card->updateContent();
	device::Modulatable* gain = card->listForTest().controlFor(0);
	gain->beginAmountGesture();
	gain->setAmount(0.5f);
	gain->endAmountGesture();
	REQUIRE(gain->amountFor(mod.source()) == 0.5f);
	services.routed = 1u;
	const auto say = [&](uint32_t flags) {
		probeOf(storage).reuseGain(rawPlugin(storage), probe::kGainParamId, "Gain", 0.0, 2.0, 0.5, flags);
		pl::kAudioOps.service(storage);
		(void)card->updateContent();
	};
	say(0); // neither automatable nor modulatable now
	device::Modulatable* quiet = card->listForTest().controlFor(1); // after the Mode
	REQUIRE(quiet != nullptr);
	REQUIRE(std::string(quiet->desc().name) == "Gain");
	CHECK(quiet->text() == "unavailable");
	CHECK_FALSE(quiet->display().isDestination);
	CHECK_FALSE(quiet->display().armed);
	CHECK(r.d->f.deviceHost.routeAmount(mod.source(), backplane::Destination::control(r.d->device, pl::kFirstBank)) == 0.5f);
	say(CLAP_PARAM_IS_AUTOMATABLE);
	device::Modulatable* back = card->listForTest().controlFor(0);
	REQUIRE(std::string(back->desc().name) == "Gain");
	CHECK(back->display().isDestination);
	CHECK(back->display().armed);
	CHECK(back->amountFor(mod.source()) == 0.5f);
	(void)mod.arm(false);
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("a Plugin card row nothing stands on offers expose to host and the pick takes a control and pins it") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	CardServices services { r.d.get(), 0 };
	services.give(storage);
	ui::Knob* knob = card->listForTest().rowFor(1); // the Mode: a host slot needs no modulation
	REQUIRE(knob != nullptr);
	std::optional<visage::PopupMenu> menu = knob->contextMenu();
	REQUIRE(menu.has_value());
	int exposeId = -1;
	for (const SeenRow& row : rowsOf(*menu)) {
		exposeId = row.label == "Expose to host" ? row.id : exposeId;
	}
	REQUIRE(exposeId == ui::kControlMenuExpose);
	CHECK(pl::statusForTest(storage).boundCount == 0); // looking at the menu takes nothing
	menu->onSelection().callback(exposeId);
	CHECK(pl::controlOf(storage, probe::kModeParamId) == 0);
	CHECK(knob->control()->hostSlot().state == device::HostSlotStatus::State::Pinned);
	CHECK(knob->hostMarked());
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("the In use switch leaves in the list only the rows something stands on in the plugin's order and the pinned row alone") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	CardServices services { r.d.get(), 0 };
	services.give(storage);
	ui::KnobList& list = card->listForTest();
	ui::SwitchChip* chip = card->inUseForTest();
	REQUIRE(chip != nullptr);
	// ON THE HEAD, inside the card's width and clear of the enable square, and the name stops before it.
	CHECK(chip->y() + chip->height() <= 24.0f);
	CHECK(chip->x() + chip->width() <= card->enableBounds().x());
	CHECK(card->headLayout().nameBox.right() <= chip->x());
	const auto press = [&] {
		chip->onMouseDown().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
		chip->onMouseUp().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
		(void)card->updateContent();
	};
	// THE MODE TAKES CONTROL 0 AND THE GAIN CONTROL 1, so that the bank's order is not the plugin's.
	REQUIRE(pl::acquireControl(storage, probe::kModeParamId) == 0);
	REQUIRE(pl::acquireControl(storage, probe::kGainParamId) == 1);
	(void)card->updateContent();
	press();
	// BOUND AND NOTHING ON EITHER: neither is in use.
	CHECK(chip->control().value() == 1.0);
	CHECK(list.rowFor(0) == nullptr);
	CHECK(list.contentHeight() <= 0.0f);
	// A PIN ON THE MODE: it alone, first in the list though second of the plugin's.
	services.standing = 0b01u;
	(void)card->updateContent();
	REQUIRE(list.rowFor(0) != nullptr);
	CHECK(std::string(list.rowFor(0)->label()) == "Mode");
	CHECK(list.rowFor(1) == nullptr);
	// A PIN ON THE GAIN INSTEAD: it alone. THEN ONE ON THE MODE TOO: both, the gain first as the plugin has them.
	services.standing = 0b10u;
	(void)card->updateContent();
	REQUIRE(list.rowFor(0) != nullptr);
	CHECK(std::string(list.rowFor(0)->label()) == "Gain");
	CHECK(list.rowFor(1) == nullptr);
	services.standing = 0b11u;
	(void)card->updateContent();
	REQUIRE(list.rowFor(1) != nullptr);
	CHECK(std::string(list.rowFor(0)->label()) == "Gain");
	CHECK(std::string(list.rowFor(1)->label()) == "Mode");
	// THE PINNED ROW IS NOT FILTERED: the mode touched, with only the gain in use.
	services.standing = 0b10u;
	card->listForTest().controlFor(1)->beginGesture();
	card->listForTest().controlFor(1)->endGesture();
	(void)card->updateContent();
	REQUIRE(card->pinnedForTest() != nullptr);
	CHECK(std::string(card->pinnedForTest()->label()) == "Mode");
	CHECK(list.rowFor(1) == nullptr);
	// OFF AGAIN: every parameter.
	services.standing = 0;
	press();
	CHECK(chip->control().value() == 0.0);
	REQUIRE(list.rowFor(1) != nullptr);
	CHECK(std::string(list.rowFor(1)->label()) == "Mode");
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("a Plugin card with a full bank says so under the status line and aloud") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	void* storage = r.inst->storage;
	// SIXTEEN PARAMETERS BOUND AND EACH PINNED, none of them the probe's Mode.
	pl::Body body;
	body.format = pl::kFormatClap;
	body.id = probe::kPluginId;
	for (uint32_t k = 0; k < 16; ++k) {
		pl::Binding b;
		b.id = k == 0 ? probe::kGainParamId : 100u + k;
		b.name = "p" + std::to_string(k);
		body.bindings.push_back(b);
	}
	std::vector<uint8_t> bytes;
	REQUIRE(pl::encodeBody(body, &bytes));
	REQUIRE(pl::kBodyOps.loadState(storage, bytes.data(), bytes.size()));
	CardServices services { r.d.get(), 0xFFFFu };
	services.give(storage);
	struct Heard final : ui::Notifier {
		std::vector<std::string> said;
		void say(std::string_view text) override { said.emplace_back(text); }
	} heard;
	ui::WidgetRegistry registry;
	ui::PluginCard card(r.d->f.deviceHost, registry, r.d->device, &heard);
	card.setBounds(0, 0, r.d->card->width(), ui::kCardUnitHeight);
	(void)card.updateContent();
	CHECK(card.noticeShown().empty());
	CHECK_FALSE(card.listForTest().controlFor(1)->exposeToHost(nullptr));
	(void)card.updateContent();
	const std::string full = "16 plugin parameters in use: remove a route or a host pin to use another";
	CHECK(card.noticeShown() == full);
	CHECK(std::count(heard.said.begin(), heard.said.end(), full) == 1);
	CHECK(card.pinnedTop() == 28.0f + 4.0f * 11.0f + 6.0f);
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("an armed source glows the plugin's frame and Escape there ends the assign") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r || std::getenv("DISPLAY") == nullptr) {
		return;
	}
	void* storage = r.inst->storage;
	ui::ModState mod;
	{
		ui::WidgetRegistry registry;
		ui::PluginCard card(r.d->f.deviceHost, registry, r.d->device);
		card.setModulation(&mod, nullptr);
		card.pressOpenForTest();
		REQUIRE(pl::editorInfo(storage).open);
		const feathers::hosting::PluginFrame* frame = pl::frameForTest(storage);
		REQUIRE(frame != nullptr);
		CHECK_FALSE(frame->glow());
		(void)mod.arm(true);
		(void)card.updateContent();
		CHECK(frame->glow());
		// IN THE HOST'S OWN MAPPING COLOUR, handed on by the card.
		uint32_t pixel = 0;
		for (int i = 0; i < 100 && pixel != (ui::kModulation & 0xFFFFFFu); ++i) {
			pl::kAudioOps.service(storage); // the window draws on the device's beat
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			REQUIRE(frame->pixelAt(frame->margin() / 2 + 1, frame->contentRect().y + 10, &pixel));
		}
		CHECK(pixel == (ui::kModulation & 0xFFFFFFu));
		pl::pressEscapeForTest(storage);
		(void)card.updateContent();
		CHECK_FALSE(mod.armed());
		CHECK_FALSE(frame->glow());
		(void)mod.arm(true);
		(void)card.updateContent();
		REQUIRE(frame->glow());
	}
	// A CARD THAT GOES takes its glow with it.
	CHECK_FALSE(pl::frameForTest(storage)->glow());
	(void)mod.arm(false);
	pl::closeEditor(storage);
}

TEST_CASE("the Plugin card hides the open control for a plugin with no editor, and says so; a missing plugin says it is missing") {
	{
		PluginCardRig r(FEATHERS_CLAP_OTHER_PATH, false);
		if (!r) {
			return;
		}
		CHECK_FALSE(r.d->card->openButtonShown()); // hidden, not greyed
		CHECK(r.d->card->statusShown() == "this plugin has no editor");
		CHECK(r.d->card->pinnedTop() == 28.0f + ui::PluginCard::kStatusHeight + ui::PluginCard::kRowGap);
	}
	{
		PluginCardRig r(nullptr, true);
		if (!r) {
			return;
		}
		CHECK_FALSE(r.d->card->openButtonShown());
		CHECK(r.d->card->statusShown().find("plugin missing") == 0);
		CHECK(r.d->card->nameShown() == probe::kPluginId);
		CHECK(r.d->card->listForTest().rowWidgets() == 0);
	}
}

TEST_CASE("the Plugin card of a blocklisted plugin says it is blocked, why, and where to clear it, in room of its own above the cells") {
	namespace fs = std::filesystem;
	setGuest(nullptr);
	if (!registered()) {
		return;
	}
	pl::setEnvOverrideAllowed(false); // only the scan's road consults the blocklist
	const fs::path root = fs::temp_directory_path() / ("feathers-blocked-card-" + std::to_string(::getpid()));
	fs::create_directories(root);
	const std::string reason = "the process ended while this file was being scanned (it most likely crashed)";
	std::ofstream(root / "blocklist.txt") << "block\t/plugins/broken.clap\t0\t" << reason << '\n';
	feathers::hosting::DirectoryPaths paths;
	paths.blocklistFile = root / "blocklist.txt";
	feathers::hosting::PluginDirectory directory(paths, feathers::hosting::makeInProcessScanner());
	directory.load();
	feathers::hosting::setPluginDirectoryForTest(&directory);
	{
		PluginInstance inst;
		inst.loadProbeBody("/plugins/broken.clap");
		DynCardFixture<ui::PluginCard> d(pl::kTraits.tag);
		d.f.bridge.fxBodies().attach(d.device, inst.storage);
		(void)d.card->updateContent();
		ui::PluginCard* card = d.card;
		CHECK(card->statusShown() == std::string("plugin blocked: ") + probe::kPluginId);
		const std::string notice = "broken.clap: " + reason + ". Clear it in Settings, Plugin Locations.";
		CHECK(card->noticeShown() == notice);
		// THE WHOLE NOTICE FITS the room made for it, at the card's width.
		const float textWidth = static_cast<float>(card->width()) - 2.0f * ui::PluginCard::kPad;
		const std::vector<std::string> lines = ui::wrappedLines(notice, ui::font(ui::kKnobLabelSize), textWidth);
		CHECK(lines.size() >= 2);
		CHECK(lines.size() <= ui::PluginCard::kNoticeLines);
		// THE ROOM: four lines and a gap above the pinned row, and the card is that much taller than one with nothing to say.
		constexpr float kRoom = 4.0f * 11.0f + 6.0f;
		CHECK(card->pinnedTop() == 28.0f + kRoom);
		CHECK(card->laneHeightAt(static_cast<float>(card->width())) == fittedCard(*card, 0, false) + kRoom);
		CHECK(card->listForTest().rowWidgets() == 0); // no plugin, no parameters to list
		d.f.bridge.fxBodies().detach(d.device);
	}
	feathers::hosting::setPluginDirectoryForTest(nullptr);
	pl::setEnvOverrideAllowed(true);
	std::error_code ec;
	fs::remove_all(root, ec);
}

namespace {

/// THE CARD'S OPEN, which seats the editor in our own kind of window; the frame it made.
const feathers::hosting::PluginFrame* openedFrame(PluginCardRig& r) {
	r.d->card->pressOpenForTest();
	REQUIRE(pl::editorInfo(r.inst->storage).open);
	const feathers::hosting::PluginFrame* frame = pl::frameForTest(r.inst->storage);
	REQUIRE(frame != nullptr);
	return frame;
}

} // namespace

TEST_CASE("the plugin editor's window is borderless with our head over the plugin's window at native widths and follows a resize at either scale") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	for (const float scale : { 1.0f, 1.75f }) {
		CAPTURE(scale);
		PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
		if (!r) {
			return;
		}
		r.d->card->setDpiScale(scale);
		const feathers::hosting::PluginFrame* frame = openedFrame(r);
		const ui::PluginWindowFacts facts = ui::pluginWindowFacts(frame);
		REQUIRE(facts.panel != nullptr); // our kind, not the plain frame
		ui::window_kind::Facts native;
		REQUIRE(ui::window_kind::facts(frame->windowId(), &native));
		CHECK_FALSE(native.takesInput);
		// THE PROBE'S EDITOR SIZE, with the head's 28 and the pad of the panel at the editor's scale, restated.
		const auto px = [scale](float logical) { return static_cast<int>(std::lround(logical * scale)); };
		const int pad = px(ui::ExpandedOverlay::kPanelPad);
		const int head = px(28.0f);
		const auto at = frame->contentRect();
		CHECK(at.x == pad);
		CHECK(at.y == head);
		CHECK(native.width == at.width + 2 * pad);
		CHECK(native.height == at.height + head + pad);
		CHECK(std::abs(facts.headWidth - native.width) <= 1);
		CHECK(facts.panel->title() == "Feathers Test Probe");
		// THE PLUGIN ASKS FOR ANOTHER SIZE: the window and the head go with it at once.
		probeOf(r.inst->storage).guiRequestResize(rawPlugin(r.inst->storage), 640, 200);
		pl::kAudioOps.service(r.inst->storage);
		pl::kAudioOps.service(r.inst->storage);
		const ui::PluginWindowFacts after = ui::pluginWindowFacts(frame);
		REQUIRE(ui::window_kind::facts(frame->windowId(), &native));
		CHECK(frame->contentRect().width == 640);
		CHECK(native.width == 640 + 2 * pad);
		CHECK(native.height == 200 + head + pad);
		CHECK(std::abs(after.headWidth - native.width) <= 1);
		// AT ONCE, before any event of the window's is delivered: the head already spans what was asked for.
		auto* asked = const_cast<feathers::hosting::PluginFrame*>(frame);
		asked->setContentSize(500, 150);
		const ui::PluginWindowFacts now = ui::pluginWindowFacts(frame);
		CHECK(now.windowWidth == 500 + 2 * pad);
		CHECK(std::abs(now.headWidth - now.windowWidth) <= 1);
		// THE EDITOR'S SCALE CHANGES UNDER IT: the head and the margin follow, at native widths.
		const float other = scale == 1.0f ? 1.5f : 1.25f;
		r.d->card->setDpiScale(other);
		const int pad2 = static_cast<int>(std::lround(ui::ExpandedOverlay::kPanelPad * other));
		const ui::PluginWindowFacts scaled = ui::pluginWindowFacts(frame);
		CHECK(frame->margin() == pad2);
		CHECK(scaled.windowWidth == frame->contentRect().width + 2 * pad2);
		CHECK(std::abs(scaled.headWidth - scaled.windowWidth) <= 1);
		pl::closeEditor(r.inst->storage);
		ui::releaseRetiredPluginWindows();
	}
}

TEST_CASE("the plugin window's head toggles the device and opens its menu and closes the editor and its margin glows while an assign runs") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	ui::ModState mod; // declared first: the rig's card watches it, so it must outlive the rig
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	int menus = 0;
	card->onWindowMenu = [&](const ui::SlotMenuOrigin& origin) {
		++menus;
		CHECK(origin.source != nullptr);
	};
	card->setModulation(&mod, nullptr);
	const feathers::hosting::PluginFrame* frame = openedFrame(r);
	ui::ExpandedPanel* panel = ui::pluginWindowFacts(frame).panel;
	REQUIRE(panel != nullptr);
	const auto press = [&](visage::Bounds b) {
		panel->onMouseDown().callback(at(b.x() + b.width() * 0.5f, b.y() + b.height() * 0.5f));
		panel->onMouseUp().callback(at(b.x() + b.width() * 0.5f, b.y() + b.height() * 0.5f));
	};
	CHECK(panel->foldBounds().width() == 0.0f); // no marks for verbs a window of this kind does not have
	CHECK(panel->maximizeBounds().width() == 0.0f);
	// THE ENABLE SQUARE IS THE DEVICE'S.
	REQUIRE(panel->enableBounds().width() > 0.0f);
	press(panel->enableBounds());
	CHECK(r.d->f.deviceHost.fieldAt(r.d->device, pl::kEnableControl) == 0.0f);
	press(panel->enableBounds());
	CHECK(r.d->f.deviceHost.fieldAt(r.d->device, pl::kEnableControl) == 1.0f);
	REQUIRE(panel->menuBounds().width() > 0.0f);
	{
		// AND ITS DOTS ARE ON THE SCREEN (the editor's scale here is 1): pixels in the mark's rectangle that are not the head's ground beside it.
		const visage::Bounds dots = panel->menuBounds();
		int painted = 0;
		for (int i = 0; i < 100 && painted == 0; ++i) {
			pl::kAudioOps.service(storage);
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			uint32_t ground = 0;
			REQUIRE(frame->pixelAt(static_cast<int>(dots.x()) - 3, static_cast<int>(dots.y()) + 1, &ground));
			for (int x = static_cast<int>(dots.x()); x < static_cast<int>(dots.right()); ++x) {
				uint32_t pixel = 0;
				REQUIRE(frame->pixelAt(x, static_cast<int>(dots.y() + dots.height() * 0.5f), &pixel));
				painted += pixel != ground && ground != 0 ? 1 : 0;
			}
		}
		CHECK(painted >= 3);
	}
	press(panel->menuBounds());
	CHECK(menus == 1);
	// THE GLOW IN THE MARGIN while a source is armed, on the screen.
	(void)mod.arm(true);
	(void)card->updateContent();
	CHECK(frame->glow());
	for (int i = 0; i < 20; ++i) {
		pl::kAudioOps.service(storage);
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	uint32_t pixel = 0;
	REQUIRE(frame->pixelAt(frame->margin() / 2, frame->contentRect().y + 10, &pixel));
	CHECK(pixel == (ui::kModulation & 0xFFFFFFu));
	if (const char* dir = std::getenv("FEATHERS_PLUGIN_SHOT_DIR")) { // the venue for LOOKING
		char command[1024];
		std::snprintf(command, sizeof(command), "import -window 0x%llx '%s/plugin-window-armed.png'", static_cast<unsigned long long>(frame->windowId()), dir);
		MESSAGE(command << " -> " << std::system(command));
	}
	(void)mod.arm(false);
	(void)card->updateContent();
	CHECK_FALSE(frame->glow());
	// THE ✕ CLOSES THE EDITOR, on the device's next beat.
	press(panel->closeBounds());
	pl::kAudioOps.service(storage);
	CHECK_FALSE(pl::editorInfo(storage).open);
	ui::releaseRetiredPluginWindows();
}

TEST_CASE("the Plugin card paints its menu mark in both flows clear of the other head marks") {
	for (const bool horizontal : { false, true }) {
		CAPTURE(horizontal);
		PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
		if (!r) {
			return;
		}
		// THE CARD ALONE, DRAWN, with a menu bound and without: what differs inside the mark's rectangle is the mark.
		std::array<std::vector<uint8_t>, 2> drawn;
		visage::Bounds mark;
		for (const bool bound : { false, true }) {
			struct Ground final : visage::Frame {
				void draw(visage::Canvas& canvas) override {
					canvas.setColor(ui::kSurface);
					canvas.fill(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
				}
			} ground;
			ui::WidgetRegistry registry;
			ui::PluginCard card(r.d->f.deviceHost, registry, r.d->device);
			if (horizontal) {
				card.setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
			}
			if (bound) {
				card.onSlotMenu = [] {};
			}
			const float w = ui::kCardUnitWidth;
			const float h = ui::kCardUnitHeight;
			ground.addChild(&card);
			visage::ApplicationEditor editor;
			editor.setBounds(0.0f, 0.0f, w, h);
			editor.addChild(&ground);
			ground.setBounds(0.0f, 0.0f, w, h);
			card.setBounds(0.0f, 0.0f, w, h);
			(void)card.updateContent();
			editor.setWindowless(static_cast<int>(w), static_cast<int>(h));
			if (!visage::Renderer::instance().supported()) {
				MESSAGE("SKIP no renderer: " << visage::Renderer::instance().errorMessage());
				ground.removeChild(&card);
				editor.removeChild(&ground);
				return;
			}
			editor.redrawAll();
			editor.drawWindow();
			editor.drawWindow();
			if (bound) {
				mark = card.slotMenuBounds();
				REQUIRE(mark.width() > 0.0f);
				REQUIRE(mark.height() > 0.0f);
				// INSIDE THE HEAD (the top strip, or the spine at the left), and clear of the switch and the open mark.
				CHECK((horizontal ? mark.right() <= 24.0f : mark.bottom() <= 24.0f));
				const auto apart = [&](visage::Bounds o) {
					return o.width() <= 0.0f || o.right() <= mark.x() || mark.right() <= o.x() || o.bottom() <= mark.y() || mark.bottom() <= o.y();
				};
				REQUIRE(card.inUseForTest() != nullptr);
				CHECK(apart(card.headChipBounds()));
				CHECK(apart(card.expandBounds()));
				CHECK(apart(card.enableBounds()));
			}
			const visage::Screenshot& shot = editor.takeScreenshot();
			REQUIRE(shot.width() == static_cast<int>(w));
			std::vector<uint8_t>& out = drawn[bound ? 1 : 0];
			out.assign(shot.data(), shot.data() + static_cast<size_t>(shot.width()) * static_cast<size_t>(shot.height()) * 4);
			ground.removeChild(&card);
			editor.removeChild(&ground);
		}
		int painted = 0;
		for (int y = static_cast<int>(mark.y()); y < static_cast<int>(mark.bottom()); ++y) {
			for (int x = static_cast<int>(mark.x()); x < static_cast<int>(mark.right()); ++x) {
				const size_t at = (static_cast<size_t>(y) * static_cast<size_t>(ui::kCardUnitWidth) + static_cast<size_t>(x)) * 4;
				painted += std::memcmp(drawn[0].data() + at, drawn[1].data() + at, 3) != 0 ? 1 : 0;
			}
		}
		CHECK(painted >= 9); // three dots
	}
}

TEST_CASE("a real plugin's editor goes into an editor's panel and out again without being made again and its panel goes when the plugin's editor closes") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	void* storage = r.inst->storage;
	// THE EDITOR, stood in for by a window of our kind with the expanded layer in it.
	ui::ExpandedOverlay overlay;
	visage::ApplicationWindow mine;
	mine.addChild(&overlay);
	const uint64_t owner = ui::window_kind::show(mine, 700, 500, 0);
	REQUIRE(owner != 0);
	ui::window_kind::applyScale(mine, 1.0f, 700, 500);
	overlay.setBounds(0.0f, 0.0f, 700.0f, 500.0f);
	ui::window_kind::raise(owner);
	REQUIRE(pl::openEditor(storage, owner, 1.0, ui::pluginWindowMaker({ &r.d->f.deviceHost, &pl::kDescriptor, r.d->device, "Probe", {} })));
	const hosting::PluginFrame* frame = pl::frameForTest(storage);
	const uint64_t own = frame->windowId();
	const uint64_t view = frame->contentWindow();
	const uint64_t guest = probeOf(storage).guiWindow(rawPlugin(storage));
	REQUIRE(guest != 0);
	const auto beat = [&] {
		for (int i = 0; i < 20; ++i) {
			ui::dockPluginWindows(owner, overlay);
			(void)overlay.updateContent();
			if (mine.window() != nullptr) {
				mine.window()->processPluginFdEvents();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	};
	const auto press = [](ui::ExpandedPanel& panel) {
		const visage::Bounds at = panel.detachBounds();
		REQUIRE(at.width() > 0.0f);
		visage::MouseEvent e {};
		e.event_frame = &panel;
		e.position = { at.x() + at.width() * 0.5f, at.y() + at.height() * 0.5f };
		panel.processMouseDown(e);
	};
	beat();
	for (const int round : { 1, 2 }) {
		CAPTURE(round);
		press(*ui::pluginWindowFacts(frame).panel);
		beat();
		const uint64_t panel = ui::pluginWindowFacts(frame).dockedPanel;
		REQUIRE(panel != 0);
		CHECK(ui::window_kind::within(guest, view));
		CHECK(ui::window_kind::within(view, owner));
		// THE PLUGIN'S OWN PIXELS, in the editor's window where the panel stands them.
		const visage::Point at = overlay.contentForTest(panel)->positionInWindow();
		uint32_t seen = 0;
		REQUIRE(ui::window_kind::pixelAt(owner, static_cast<int>(at.x) + 4 + probe::kGuiWidth / 2, static_cast<int>(at.y) + 4 + probe::kGuiHeight / 2, &seen));
		CHECK(seen == probe::kGuiColor);
		press(*overlay.panelForTest(panel));
		beat();
		CHECK(ui::pluginWindowFacts(frame).dockedPanel == 0);
		CHECK(ui::window_kind::within(view, own));
		CHECK_FALSE(ui::window_kind::within(view, owner));
	}
	probe::Report report;
	probeOf(storage).report(rawPlugin(storage), &report);
	CHECK(report.guiCreates == 1);
	CHECK(report.guiDestroys == 0);
	CHECK(report.guiParent == view); // the parent it was given, which only moved
	CHECK(probeOf(storage).guiWindow(rawPlugin(storage)) == guest);
	CHECK(probeOf(storage).guiOrderViolations() == 0);
	// CLOSED WHILE DOCKED: the plugin's editor first, its window with it, and the panel at the next beat.
	press(*ui::pluginWindowFacts(frame).panel);
	beat();
	REQUIRE(overlay.panelCount() == 1);
	pl::closeEditor(storage);
	beat();
	CHECK(overlay.panelCount() == 0);
	CHECK_FALSE(ui::window_kind::exists(view));
	probeOf(storage).report(rawPlugin(storage), &report);
	CHECK(report.guiDestroys == 1);
	CHECK(probeOf(storage).guiOrderViolations() == 0);
	ui::releaseRetiredPluginWindows();
}

TEST_CASE("the windows an editor opened are put away with it and come back where they stood with the plugin's editor open throughout") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	void* storage = r.inst->storage;
	// TWO EDITORS' WINDOWS, stood in for by windows of our kind: the plugin's window is opened above the first.
	visage::ApplicationWindow mine;
	visage::ApplicationWindow another;
	const uint64_t owner = ui::window_kind::show(mine, 300, 200, 0);
	const uint64_t other = ui::window_kind::show(another, 300, 200, 0);
	REQUIRE(owner != 0);
	REQUIRE(other != 0);
	ui::window_kind::raise(owner);
	ui::window_kind::raise(other);
	REQUIRE(pl::openEditor(storage, owner, 1.0, ui::pluginWindowMaker({ &r.d->f.deviceHost, &pl::kDescriptor, r.d->device, "Probe", {} })));
	const uint64_t frame = pl::frameForTest(storage)->windowId();
	const auto facts = [&] {
		ui::window_kind::Facts f;
		REQUIRE(ui::window_kind::facts(frame, &f));
		return f;
	};
	REQUIRE(facts().mapped);
	ui::window_kind::moveTo(frame, 311, 207); // where a hand dragged it
	// ANOTHER EDITOR HIDING LEAVES IT ALONE.
	ui::hidePluginWindows(other);
	CHECK(facts().mapped);
	// ITS OWN HIDING PUTS IT AWAY, the plugin's editor still open; twice over changes nothing.
	ui::hidePluginWindows(owner);
	CHECK_FALSE(facts().mapped);
	CHECK(pl::editorInfo(storage).open);
	ui::hidePluginWindows(owner);
	ui::window_kind::moveTo(frame, 0, 0); // whatever happens to it while away
	ui::showPluginWindows(owner);
	CHECK(facts().mapped);
	CHECK(facts().transientFor == owner);
	int x = 0;
	int y = 0;
	REQUIRE(ui::window_kind::position(frame, &x, &y));
	CHECK(x == 311);
	CHECK(y == 207);
	// A SHOW WITH NOTHING PUT AWAY MOVES NOTHING.
	ui::window_kind::moveTo(frame, 120, 90);
	ui::showPluginWindows(owner);
	REQUIRE(ui::window_kind::position(frame, &x, &y));
	CHECK(x == 120);
	pl::closeEditor(storage);
}

// A PICTURE OF THE CARD, when FEATHERS_PLUGIN_SHOT_DIR names a directory: over a plugin of many parameters, in a vertical lane and a horizontal one, with a parameter
// pinned and the list scrolled. Not an assertion: the venue for LOOKING.
TEST_CASE("The Plugin card is photographed at scale 1 and 1.75 when asked") {
	const char* dir = std::getenv("FEATHERS_PLUGIN_SHOT_DIR");
	if (dir == nullptr) {
		return;
	}
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto extra = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	extra(40);
	for (const bool horizontal : { false, true }) {
		for (const float scale : { 1.0f, 1.75f }) {
			PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
			if (!r) {
				return;
			}
			struct Ground final : visage::Frame {
				void draw(visage::Canvas& canvas) override {
					canvas.setColor(ui::kSurface);
					canvas.fill(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
				}
			} ground;
			ui::WidgetRegistry registry;
			ui::PluginCard card(r.d->f.deviceHost, registry, r.d->device);
			if (horizontal) {
				card.setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
			}
			constexpr float kMargin = 8.0f;
			const float w = ui::kCardUnitWidth + 2.0f * kMargin;
			const float h = ui::kCardUnitHeight + 2.0f * kMargin;
			ground.addChild(&card);
			visage::ApplicationEditor editor;
			editor.setDpiScale(scale);
			editor.setBounds(0.0f, 0.0f, w, h);
			editor.addChild(&ground);
			ground.setBounds(0.0f, 0.0f, w, h);
			card.setBounds(kMargin, kMargin, ui::kCardUnitWidth, ui::kCardUnitHeight);
			(void)card.updateContent();
			card.listForTest().controlFor(0)->beginGesture();
			card.listForTest().controlFor(0)->endGesture();
			card.listForTest().scrollTo(80.0f);
			(void)card.updateContent();
			editor.setWindowless(static_cast<int>(std::ceil(w * scale)), static_cast<int>(std::ceil(h * scale)));
			if (!visage::Renderer::instance().supported()) {
				MESSAGE("SKIP no renderer: " << visage::Renderer::instance().errorMessage());
				ground.removeChild(&card);
				editor.removeChild(&ground);
				extra(0);
				return;
			}
			editor.redrawAll();
			editor.drawWindow();
			editor.drawWindow();
			const visage::Screenshot& picture = editor.takeScreenshot();
			char name[96];
			std::snprintf(name, sizeof(name), "/plugin-card-%s-%.2f.png", horizontal ? "h" : "v", static_cast<double>(scale));
			picture.save(std::string(dir) + name);
			MESSAGE("saved " << dir << name << " " << picture.width() << "x" << picture.height());
			ground.removeChild(&card);
			editor.removeChild(&ground);
		}
	}
	extra(0);
}

TEST_CASE("removing the hosted plugin's device closes the menu open on its bound knob and ends the lane's card for it") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	r.d->f.bridge.setDeviceControl(r.d->device, pl::kBoundControl, 2.0f); // the row's mirror of the body's two bindings, as the device's beat writes it
	ui::Knob* knob = card->listForTest().rowFor(0);
	REQUIRE(knob != nullptr);
	std::optional<visage::PopupMenu> menu = knob->contextMenu();
	REQUIRE(menu.has_value());
	REQUIRE(ui::showMenuAt(*menu, *knob, { 0.0f, 0.0f, knob->width(), knob->height() }));
	REQUIRE(ui::menuOpenFor(*knob));
	const size_t before = r.d->lane->deviceCount();
	// THE LANE'S OWN REMOVAL ROAD (the card's menu, Delete): the card goes, and the menu with it, not left to pick on a device that is gone.
	REQUIRE(r.d->lane->removeDeviceAtLane(r.d->slot));
	CHECK(r.d->lane->deviceCount() == before - 1);
	CHECK_FALSE(ui::menuOpenFor(*knob));
	// NOTHING OF THE DEVICE IS READ AFTERWARDS: the lane lays out and the editor ticks over a chain that no longer holds it.
	r.d->lane->resized();
	for (int i = 0; i < 3; ++i) {
		(void)r.d->f.gui.tickForTest();
	}
	CHECK(r.d->lane->cardAt(r.d->slot) == nullptr);
}

TEST_CASE("the Plugin card wears the shared head furniture: the enable square, the expand mark for the editor, the menu, and the enable is the device's") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	// THE HEAD'S ENABLE SQUARE: drawn by the shared head, bound to the device's own enable (a bypass), whose faces are Off and On.
	CHECK(card->hasEnable());
	CHECK(card->enableControl() == pl::kEnableControl);
	CHECK(card->enableBounds().width() > 0.0f);
	// THE SHARED EXPAND MARK IS "OPEN THE EDITOR" for a plugin that has one, inboard of the square as every card's is, and the head's menu and fold are there too.
	CHECK(card->openButtonShown());
	REQUIRE(card->expandBounds().width() > 0.0f);
	CHECK(card->expandBounds().right() <= card->enableBounds().x());
	CHECK(card->slotMenuBounds().width() > 0.0f);
	// A PLUGIN WITH NO EDITOR OFFERS NO MARK (hidden, not greyed).
	PluginCardRig noEditor(FEATHERS_CLAP_OTHER_PATH, false);
	if (noEditor) {
		CHECK_FALSE(noEditor.d->card->openButtonShown());
		CHECK(noEditor.d->card->expandBounds().width() == 0.0f);
	}
	// THE ENABLE SQUARE WRITES THE DEVICE'S ENABLE.
	r.d->f.bridge.setDeviceControl(r.d->device, pl::kEnableControl, 0.0f);
	CHECK(r.d->f.deviceHost.fieldAt(r.d->device, pl::kEnableControl) == 0.0f);
}

TEST_CASE("a Plugin card in a lane that runs down is as tall as its rows up to five, and one height in a lane that runs across") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto extra = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_extra_params"));
	REQUIRE(extra != nullptr);
	// THE PROBE'S TWO, and of the further ones all but the hidden (i % 10 == 3) and the not automatable (i % 10 == 5).
	const auto listed = [](uint32_t further) {
		size_t n = 2;
		for (uint32_t i = 0; i < further; ++i) {
			n += i % 10 != 3 && i % 10 != 5 ? 1u : 0u;
		}
		return n;
	};
	REQUIRE(listed(1) == 3);
	REQUIRE(listed(3) == 5);
	REQUIRE(listed(48) == 40);
	for (const uint32_t further : { 0u, 1u, 3u, 48u }) {
		extra(further);
		PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
		REQUIRE(r);
		ui::PluginCard* card = r.d->card;
		const size_t rows = listed(further);
		CAPTURE(rows);
		const auto width = static_cast<float>(card->width());
		const float tall = card->laneExtent(width);
		CHECK(tall == fittedCard(*card, rows, false));
		card->setBounds(0, 0, width, tall);
		(void)card->updateContent();
		ui::KnobList& list = card->listForTest();
		const size_t shown = std::min<size_t>(rows, 5);
		CHECK(list.height() == static_cast<float>(shown) * ui::KnobList::kPitch - 6.0f);
		CHECK(list.rowFor(shown - 1) != nullptr);
		CHECK((rows <= 5 || list.rowFor(5) == nullptr)); // the sixth is scrolled to
		CHECK(list.y() + list.height() + 6.0f + card->outputStripHeightAt(width) == tall);
		card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
		CHECK(card->laneHeightAt(width) == ui::kCardUnitHeight);
		CHECK(card->laneExtent(ui::kCardUnitHeight) == ui::kCardUnitWidth);
	}
	extra(0);
}

TEST_CASE("the In use switch changes a Plugin card's height to the rows in use, down to the line saying there are none, and its neighbours in the lane move with it") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	{
		// THE HEIGHTS BY THE ROWS IN USE, over a host that says what stands on the bank.
		PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
		REQUIRE(r);
		ui::PluginCard* card = r.d->card;
		CardServices services { r.d.get(), 0 };
		services.give(r.inst->storage);
		REQUIRE(pl::acquireControl(r.inst->storage, probe::kGainParamId) == 0);
		REQUIRE(pl::acquireControl(r.inst->storage, probe::kModeParamId) == 1);
		(void)card->updateContent();
		ui::SwitchChip* chip = card->inUseForTest();
		REQUIRE(chip != nullptr);
		chip->onMouseDown().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
		chip->onMouseUp().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
		const auto width = static_cast<float>(card->width());
		CHECK(card->laneExtent(width) == fittedCard(*card, 0, true));
		services.standing = 0b01u;
		(void)card->updateContent();
		CHECK(card->laneExtent(width) == fittedCard(*card, 1, true));
		services.standing = 0b11u;
		(void)card->updateContent();
		CHECK(card->laneExtent(width) == fittedCard(*card, 2, true));
		pl::kAudioOps.setHost(r.inst->storage, feathers::device::LeafServices {});
	}
	// IN A COLUMN: the card under it stands where its height puts it, before and after, and at another scale in native pixels.
	HeldChain held;
	held.device.postChain()->prepare(48000.0, 512);
	ui::WidgetRegistry registry;
	ui::ModState mod;
	ui::EditHistory history;
	ui::ChainColumn column(held.bridge(), registry, mod, history, nullptr);
	column.setBounds(0, 0, static_cast<int>(ui::FxLaneRail::kWidth), 1200);
	setGuest(FEATHERS_CLAP_PROBE_PATH); // making a column reads the editor's settings, hosting's among them
	const DeviceInstanceId plugin = column.addDevice(pl::kTraits.tag);
	const DeviceInstanceId below = column.addDevice(feathers::fx::filter::kTraits.tag);
	REQUIRE(plugin != feathers::kNoInstance);
	REQUIRE(below != feathers::kNoInstance);
	held.bridge().drain();
	(void)column.updateCards();
	(void)column.updateCards();
	auto* card = dynamic_cast<ui::PluginCard*>(column.cardOf(plugin));
	REQUIRE(card != nullptr);
	REQUIRE(card->inUseForTest() != nullptr);
	const ui::FxCard* next = column.cardOf(below);
	const float gap = next->y() - (card->y() + card->height());
	CHECK(card->height() == fittedCard(*card, 2, false));
	const float before = next->y();
	ui::SwitchChip* chip = card->inUseForTest();
	chip->onMouseDown().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
	chip->onMouseUp().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
	CHECK(card->height() == fittedCard(*card, 0, true));
	CHECK(next->y() == before - (fittedCard(*card, 2, false) - fittedCard(*card, 0, true)));
	CHECK(next->y() - (card->y() + card->height()) == gap);
	column.setDpiScale(1.75f);
	column.setBounds(0, 0, static_cast<int>(ui::FxLaneRail::kWidth), 1201);
	CHECK(card->height() == fittedCard(*card, 0, true));
	CHECK(std::abs(card->nativeHeight() - static_cast<int>(std::lround(card->height() * 1.75f))) <= 1);
	chip->onMouseDown().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
	chip->onMouseUp().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
	CHECK(card->height() == fittedCard(*card, 2, false));
}

TEST_CASE("the plugin's window is exactly the size the plugin says at every zoom whether the plugin takes the scale or refuses it") {
	if (std::getenv("DISPLAY") == nullptr) {
		return;
	}
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto refuse = reinterpret_cast<void (*)(bool)>(module.symbol("feathers_probe_refuse_scale"));
	REQUIRE(refuse != nullptr);
	for (const bool refuses : { false, true }) {
		for (const float opened : { 1.0f, 1.75f }) {
			CAPTURE(refuses);
			CAPTURE(opened);
			refuse(refuses);
			PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
			if (!r) {
				break;
			}
			r.d->card->setDpiScale(opened);
			const feathers::hosting::PluginFrame* frame = openedFrame(r);
			for (const float scale : { opened, 1.0f, 1.25f, 1.5f, 1.75f, 1.25f }) {
				CAPTURE(scale);
				r.d->card->setDpiScale(scale);
				pl::kAudioOps.service(r.inst->storage);
				// THE PROBE'S EDITOR: its own size times the scale it took, its own size where it takes none.
				const float took = refuses ? 1.0f : scale;
				const auto at = frame->contentRect();
				CHECK(at.width == static_cast<int>(std::lround(probe::kGuiWidth * took)));
				CHECK(at.height == static_cast<int>(std::lround(probe::kGuiHeight * took)));
				// AND ONLY OUR HEAD AND MARGIN FOLLOW THE ZOOM.
				const int pad = static_cast<int>(std::lround(ui::ExpandedOverlay::kPanelPad * scale));
				ui::window_kind::Facts native;
				REQUIRE(ui::window_kind::facts(frame->windowId(), &native));
				CHECK(at.x == pad);
				CHECK(native.width == at.width + 2 * pad);
			}
			pl::closeEditor(r.inst->storage);
			ui::releaseRetiredPluginWindows();
		}
	}
	refuse(false);
}
