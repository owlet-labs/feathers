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
#include "fx/plugin/declared_device.h"
#include "plugin/ui/card_factory.h"
#include "fx/plugin/plugin_types.h"
#include "hosting/clap_guest.h"
#include "hosting/module.h"
#include "hosting/plugin_directory.h"
#include "fx/owltt/owltt_types.h"
#include "mod/lfo/lfo_types.h"
#include "fx/fmsource/fm_source_types.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fm_source_card.h"
#include "plugin/ui/mod_panel.h"
#include "plugin/ui/mod_state.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/plugin_card.h"
#include "plugin/ui/source_arm.h"
#include "plugin/ui/tooltip.h"
#include "rack/chain_record.h"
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
#include <span>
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
	/// Every bank control has a host pin on it (the masks above name the first 32 alone).
	bool allStand = false;
	void give(void* storage) {
		feathers::device::LeafServices s;
		s.host = this;
		s.setOwnField = [](void* host, feathers::DeviceInstanceId, size_t control, float value) { static_cast<CardServices*>(host)->fixture->set(control, value); };
		s.controlUse = [](void* host, feathers::DeviceInstanceId, size_t control) {
			const auto* self = static_cast<CardServices*>(host);
			const size_t bit = control - pl::kFirstBank;
			const bool pinned = self->allStand || (bit < 32u && ((self->standing >> bit) & 1u) != 0u);
			return (pinned ? feathers::device::kControlHostPinned : 0u)
			       | (bit < 32u && ((self->routed >> bit) & 1u) != 0u ? feathers::device::kControlRouted : 0u);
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
	// EVERY CONTROL BOUND AND EACH PINNED, none of them to the probe's Mode.
	pl::Body body;
	body.format = pl::kFormatClap;
	body.id = probe::kPluginId;
	for (uint32_t k = 0; k < pl::kBankSize; ++k) {
		pl::Binding b;
		b.id = k == 0 ? probe::kGainParamId : 100u + k;
		b.name = "p" + std::to_string(k);
		body.bindings.push_back(b);
	}
	std::vector<uint8_t> bytes;
	REQUIRE(pl::encodeBody(body, &bytes));
	REQUIRE(pl::kBodyOps.loadState(storage, bytes.data(), bytes.size()));
	CardServices services { r.d.get(), 0u };
	services.allStand = true;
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
	const std::string full = "240 plugin parameters in use: remove a route or a host pin to use another";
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
	std::ofstream(root / "blocklist.txt") << "block\t/plugins/broken.clap\t0\t" << reason << "\t2\n"; // a crash of this build: the entry carries its generation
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

TEST_CASE("a drag in the plugin's editor during an assign makes the route and sets its amount as one undo step and Alt held leaves the press to the plugin") {
	ui::ModState mod; // declared first: the rig's card watches it, so it must outlive the rig
	ui::EditHistory history;
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, false);
	if (!r) {
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	CardServices services { r.d.get(), 0 };
	services.give(storage);
	card->setModulation(&mod, &history);
	const probe::Extension& ext = probeOf(storage);
	const clap_plugin* plugin = rawPlugin(storage);
	const feathers::device::Source source = mod.source();
	(void)card->updateContent();
	const auto drag = [&](uint32_t phase, double travel) {
		const int answer = ext.assignDrag(plugin, probe::kGainParamId, phase, travel);
		(void)card->updateContent();
		return answer;
	};
	// NO ASSIGN HELD: the press is the plugin's, and nothing is made of it.
	CHECK(drag(OPTIN_PMD_DRAG_BEGIN, 0.0) == 0);
	CHECK(drag(OPTIN_PMD_DRAG_MOVE, 0.5) == 0);
	CHECK(pl::controlOf(storage, probe::kGainParamId) < 0);
	mod.arm(true);
	(void)card->updateContent();
	const size_t steps = history.length();
	const double held = pl::paramValueOf(storage, probe::kGainParamId);
	CHECK(drag(OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	const int bank = pl::controlOf(storage, probe::kGainParamId);
	REQUIRE(bank >= 0);
	const feathers::backplane::Destination onto = feathers::backplane::Destination::control(r.d->device, pl::kFirstBank + static_cast<size_t>(bank));
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == ui::Knob::kRouteSeedAmount); // the press, as on our own knob
	CHECK(drag(OPTIN_PMD_DRAG_MOVE, 0.25) == 1);
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == doctest::Approx(ui::Knob::kRouteSeedAmount + 0.25f));
	CHECK(drag(OPTIN_PMD_DRAG_MOVE, -0.1) == 1); // the travel is the whole drag so far, not a step
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == doctest::Approx(ui::Knob::kRouteSeedAmount - 0.1f));
	CHECK(history.length() == steps);
	CHECK(drag(OPTIN_PMD_DRAG_END, 0.0) == 1);
	CHECK(history.length() == steps + 1);
	CHECK(pl::paramValueOf(storage, probe::kGainParamId) == held); // no value moved
	history.undo();
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == 0.0f);
	history.redo();
	// A SECOND DRAG begins from the amount that stands, and one dragged back to nothing leaves no route.
	CHECK(drag(OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == doctest::Approx(ui::Knob::kRouteSeedAmount - 0.1f));
	CHECK(drag(OPTIN_PMD_DRAG_MOVE, -(static_cast<double>(ui::Knob::kRouteSeedAmount) - 0.11)) == 1);
	CHECK(drag(OPTIN_PMD_DRAG_END, 0.0) == 1);
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == 0.0f);
	// ALT HELD: the assign is suspended in the plugin's editor as on our own controls: nothing says assigning, and the press is the plugin's.
	(void)mod.setBypass(true);
	(void)card->updateContent();
	REQUIRE(ext.queryModDisplay(plugin, probe::kGainParamId));
	probe::Report report {};
	ext.report(plugin, &report);
	CHECK((report.modRead[0].flags & (OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE)) == 0u);
	const size_t before = history.length();
	CHECK(drag(OPTIN_PMD_DRAG_BEGIN, 0.0) == 0);
	CHECK(ext.assignClick(plugin, probe::kGainParamId) == 0);
	CHECK(r.d->f.deviceHost.routeAmount(source, onto) == 0.0f);
	CHECK(history.length() == before);
	(void)mod.setBypass(false);
	(void)card->updateContent();
	CHECK(drag(OPTIN_PMD_DRAG_BEGIN, 0.0) == 1);
	// THE ASSIGN ENDED UNDER THE HAND: the gesture closes with what was set.
	mod.arm(false);
	(void)card->updateContent();
	CHECK(history.length() == before + 1);
	card->setModulation(nullptr, nullptr);
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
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

namespace {
/// A card of `n` outputs and no body, for its strip.
struct ManyOutputsCard final : ui::FxCard {
	std::vector<std::string> names;
	std::vector<feathers::device::SourceDesc> outs;
	feathers::device::Descriptor made;
	explicit ManyOutputsCard(size_t n) {
		for (size_t k = 0; k < n; ++k) {
			names.push_back("Phase " + std::to_string(k));
		}
		for (const std::string& name : names) {
			outs.push_back(feathers::device::SourceDesc { .key = name.c_str(), .name = name.c_str() });
		}
		made = feathers::device::Descriptor { .traits = { .tag = "TMNY", .name = "Many", .hasCard = true, .hasExpanded = false, .perVoiceControl = -1 },
			                                    .params = {},
			                                    .outputs = outs };
	}
	const feathers::device::Descriptor* descriptor() const override { return &made; }
	float laneHeightAt(float) const override { return ui::kCardUnitHeight; }
	void drawContent(visage::Canvas&) override {}
	size_t outputRowCap() const override { return 5; }
};
} // namespace

TEST_CASE("a card that caps its outputs strip shows that many rows and the wheel over a chip or the strip scrolls to every one of the rest") {
	for (const size_t n : { size_t { 16 }, size_t { 64 } }) {
		CAPTURE(n);
		ui::ModState mod;
		ManyOutputsCard card(n);
		card.setBounds(0.0f, 0.0f, ui::kCardUnitWidth, ui::kCardUnitHeight);
		const auto width = static_cast<float>(card.width());
		const size_t needed = card.outputRowsNeededAt(width);
		REQUIRE(needed > 5);
		CHECK(card.outputRows() == 5);
		CHECK(card.ownFrame().outputs.height() == 5.0f * 22.0f);
		std::vector<std::unique_ptr<ui::SourceArm>> arms;
		std::vector<ui::SourceArm*> placed;
		for (size_t k = 0; k < n; ++k) {
			arms.push_back(std::make_unique<ui::SourceArm>(mod, feathers::device::Source::output(1, k), card.names[k]));
			placed.push_back(arms.back().get());
		}
		std::vector<bool> seen(n, false);
		const auto place = [&] {
			ui::layOutCardOutputArms(card, placed);
			const visage::Bounds strip = card.ownFrame().outputs;
			for (size_t k = 0; k < n; ++k) {
				if (!arms[k]->isVisible()) {
					continue;
				}
				seen[k] = true;
				CAPTURE(k);
				CHECK(arms[k]->y() >= strip.y() - 0.5f);
				CHECK(arms[k]->y() + arms[k]->height() <= strip.bottom() + 0.5f);
				CHECK(arms[k]->x() + arms[k]->width() <= strip.right() - ui::ScrollColumn::kBarWidth); // clear of the bar
			}
		};
		card.onFoldChanged = place; // as a lane re-lays itself
		place();
		CHECK(arms.front()->isVisible());
		CHECK_FALSE(arms.back()->isVisible());
		visage::MouseEvent down;
		down.wheel_delta_y = -1.0f;
		ui::SourceArm* under = arms.front().get();
		for (size_t i = 0; i < needed; ++i) {
			const auto shown = std::find_if(arms.begin(), arms.end(), [](const auto& a) { return a->isVisible(); });
			REQUIRE(shown != arms.end());
			under = shown->get();
			CHECK(under->mouseWheel(down)); // consumed, at the end too
		}
		CHECK(card.outputScroll() == needed - 5);
		CHECK(arms.back()->isVisible());
		CHECK_FALSE(arms.front()->isVisible());
		CHECK(std::all_of(seen.begin(), seen.end(), [](bool s) { return s; }));
		// OVER THE STRIP BETWEEN CHIPS the card hears it; over the body it is not the strip's.
		visage::MouseEvent up;
		up.wheel_delta_y = 1.0f;
		const visage::Bounds strip = card.ownFrame().outputs;
		up.position = { strip.x() + 1.0f, strip.y() + 1.0f };
		CHECK(card.mouseWheel(up));
		CHECK(card.outputScroll() == needed - 6);
		up.position = { strip.x() + 1.0f, strip.y() - 20.0f };
		CHECK_FALSE(card.mouseWheel(up));
		CHECK(card.outputScroll() == needed - 6);
	}
}

TEST_CASE("sixteen and sixty-four sources in a lane that runs across leave the Plugin card its pinned row and five rows of list with every source reached in the strip") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	namespace dev = feathers::fx::plugin::declared;
	for (const size_t n : { size_t { 16 }, size_t { 64 } }) {
		CAPTURE(n);
		dev::forgetAllForTest();
		dev::Body body;
		body.pluginId = "com.example.many-sources";
		body.name = "Many Sources";
		for (uint32_t k = 0; k < 6; ++k) {
			feathers::hosting::Declaration::Control c;
			c.key = "c" + std::to_string(k);
			c.name = "Control " + std::to_string(k);
			body.said.controls.push_back(c);
		}
		for (size_t k = 0; k < n; ++k) {
			body.said.sources.push_back({ "s" + std::to_string(k), "Phase " + std::to_string(k), 0u });
		}
		std::vector<uint8_t> bytes;
		REQUIRE(dev::encodeBody(body, &bytes));
		const feathers::device::Tag tag = feathers::hosting::tagFor(body.pluginId);
		const std::string tagged(tag.begin(), tag.end());
		const feathers::device::Descriptor* d = dev::learn(tagged.c_str(), bytes.data(), bytes.size());
		REQUIRE(d != nullptr);
		REQUIRE(d->outputCount() == n);
		ui::ModState mod; // before what watches it
		void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
		d->audio->construct(storage);
		d->audio->prepare(storage, 48000.0, 4096);
		REQUIRE(d->bodyLoader()(storage, bytes.data(), bytes.size()));
		DynCardFixture<ui::PluginCard> fixture(d->traits.tag);
		fixture.f.bridge.fxBodies().attach(fixture.device, storage);
		struct Ground final : visage::Frame {
			void draw(visage::Canvas& canvas) override {
				canvas.setColor(ui::kSurface);
				canvas.fill(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
			}
		} ground;
		ui::WidgetRegistry registry;
		ui::PluginCard card(fixture.f.deviceHost, registry, fixture.device);
		std::vector<std::unique_ptr<ui::SourceArm>> arms;
		std::vector<ui::SourceArm*> placed;
		card.setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
		ground.addChild(&card);
		ground.setBounds(0.0f, 0.0f, ui::kCardUnitWidth, ui::kCardUnitHeight);
		card.setBounds(0.0f, 0.0f, ui::kCardUnitWidth, ui::kCardUnitHeight);
		(void)card.updateContent();
		for (size_t k = 0; k < n; ++k) {
			arms.push_back(std::make_unique<ui::SourceArm>(mod, feathers::device::Source::output(fixture.device, k), "Phase " + std::to_string(k)));
			placed.push_back(arms.back().get());
			ground.addChild(arms.back().get(), false);
		}
		card.onFoldChanged = [&] { ui::layOutCardOutputArms(card, placed); };
		card.listForTest().controlFor(0)->beginGesture();
		card.listForTest().controlFor(0)->endGesture();
		(void)card.updateContent();
		// AS WITH THE PLUGIN RUNNING: every source shown (a card whose plugin is not here shows none, and there is none of this name to run).
		fixture.f.deviceHost.setOutputsShown(fixture.device, ~uint64_t { 0 });
		card.resized();
		ui::layOutCardOutputArms(card, placed);
		const float five = 5.0f * ui::KnobList::kPitch - ui::KnobList::kRowGap;
		CHECK(card.listForTest().height() >= five);
		REQUIRE(card.pinnedForTest() != nullptr);
		CHECK(card.pinnedForTest()->y() + card.pinnedForTest()->height() <= card.listForTest().y());
		CHECK(card.listForTest().y() + card.listForTest().height() <= card.ownFrame().outputs.y());
		CHECK(card.outputRows() <= 5);
		CHECK(card.outputRows() >= 1);
		if (const char* dir = std::getenv("FEATHERS_PLUGIN_SHOT_DIR"); dir != nullptr && n == 16) {
			visage::ApplicationEditor editor;
			editor.setDpiScale(1.0f);
			editor.setBounds(0.0f, 0.0f, ui::kCardUnitWidth, ui::kCardUnitHeight);
			editor.addChild(&ground);
			editor.setWindowless(static_cast<int>(ui::kCardUnitWidth), static_cast<int>(ui::kCardUnitHeight));
			if (visage::Renderer::instance().supported()) {
				editor.redrawAll();
				editor.drawWindow();
				editor.drawWindow();
				editor.takeScreenshot().save(std::string(dir) + "/strip-across-16.png");
			}
			editor.removeChild(&ground);
		}
		for (size_t step = 0; step < card.outputRowsNeededAt(static_cast<float>(card.width())); ++step) {
			(void)card.scrollOutputs(1);
		}
		CHECK(arms.back()->isVisible());
		CHECK(card.listForTest().height() >= five); // scrolling moves nothing else
		ground.removeChild(&card);
		for (auto& arm : arms) {
			ground.removeChild(arm.get());
		}
		fixture.f.bridge.fxBodies().detach(fixture.device);
		d->audio->destruct(storage);
		::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	}
	dev::forgetAllForTest();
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
TEST_CASE("level 3: a declared device whose plugin is missing or declares nothing this version reads greys its rows under a line saying so and keeps what stands on them") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	namespace dev = feathers::fx::plugin::declared;
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto declare = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_declare"));
	REQUIRE(declare != nullptr);
	/// What the plugin declares by the time the saved device runs (0: nothing, as a plugin of another draft answers; 8: what no host takes), or no plugin.
	struct Live {
		uint32_t variant;
		bool gone;
		std::string says;
	};
	const Live lives[] = { { 1, false, "" },
		                   { 0, false, pl::kUnreadDeclarationMessage },
		                   { 8, false, pl::kUnreadDeclarationMessage },
		                   { 1, true, std::string("plugin missing: ") + probe::kPluginId } };
	for (const Live& live : lives) {
		CAPTURE(live.variant);
		CAPTURE(live.gone);
		const bool deaf = !live.says.empty();
		setGuest(FEATHERS_CLAP_PROBE_PATH);
		declare(1);
		dev::forgetAllForTest();
		std::vector<uint8_t> bytes;
		const std::string tag = dev::arrivalFor(probe::kPluginId, "Declared Probe", FEATHERS_CLAP_PROBE_PATH, &bytes);
		REQUIRE_FALSE(tag.empty());
		// A FRESH PROCESS meets the patch with the plugin as it now is.
		dev::forgetAllForTest();
		declare(live.variant);
		if (live.gone) {
			setGuest(nullptr);
		}
		std::string why;
		const feathers::device::Descriptor* d = dev::learn(tag.c_str(), bytes.data(), bytes.size(), &why);
		REQUIRE_MESSAGE(d != nullptr, why);
		void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
		d->audio->construct(storage);
		d->audio->prepare(storage, 48000.0, 4096);
		REQUIRE(d->bodyLoader()(storage, bytes.data(), bytes.size()));
		{
			ui::ModState mod; // declared first: the card watches it
			DynCardFixture<ui::PluginCard> fixture(d->traits.tag);
			fixture.f.bridge.fxBodies().attach(fixture.device, storage);
			ui::PluginCard* card = fixture.card;
			// A ROUTE AND A HOST PIN THAT STAND on the drive before the card looks.
			const size_t lfoSlot = fixture.f.bridge.addRackDevice(feathers::mod::lfo::kTraits.tag);
			REQUIRE(lfoSlot != feathers::kNoPosition);
			const auto source = feathers::backplane::Source::output(fixture.f.bridge.rackDeviceAt(lfoSlot), 0);
			const auto onto = feathers::backplane::Destination::control(fixture.device, 1);
			fixture.f.bridge.setRouteAmount(source, onto, 0.25f);
			REQUIRE(fixture.f.bridge.routeAmount(source, onto) == 0.25f);
			std::string displaced;
			REQUIRE(fixture.f.deviceHost.exposeToHost(fixture.device, 1, &displaced));
			card->setModulation(&mod, nullptr);
			(void)mod.arm(true);
			(void)card->updateContent();
			card->setBounds(0, 0, card->width(), card->laneExtent(static_cast<float>(card->width())));
			(void)card->updateContent();
			CHECK(card->statusShown() == live.says);
			if (deaf && !live.gone) {
				// THE LINE IS ONE LINE at the card's width.
				const float textWidth = static_cast<float>(card->width()) - 2.0f * ui::PluginCard::kPad;
				CHECK(ui::wrappedLines(card->statusShown(), ui::font(ui::kKnobLabelSize), textWidth).size() == 1);
			}
			ui::KnobList& list = card->listForTest();
			for (size_t k = 0; k < 3; ++k) {
				CAPTURE(k);
				REQUIRE(list.rowFor(k) != nullptr);
				CHECK(list.rowFor(k)->usable() == !deaf);
				CHECK((list.controlFor(k)->unavailable() != nullptr) == deaf);
			}
			feathers::device::Modulatable* gain = list.controlFor(0);
			feathers::device::Modulatable* drive = list.controlFor(1);
			CHECK(drive->display().isDestination == !deaf);
			CHECK(drive->display().armed == !deaf);
			CHECK(gain->hostSlot().canExpose == !deaf);
			CHECK(drive->hostSlot().state == fixture.f.deviceHost.hostSlotOf(fixture.device, 1).state);
			CHECK(fixture.f.deviceHost.hostSlotOf(fixture.device, 1).state == feathers::device::HostSlotStatus::State::Pinned);
			if (deaf) {
				// NOTHING THE ROWS ARE ASKED MOVES ANYTHING: no value, no route, no new pin; what stood still stands.
				const float before = fixture.f.deviceHost.fieldAt(fixture.device, 1);
				drive->beginGesture();
				drive->setValue(0.75);
				drive->endGesture();
				drive->releaseValue(0.5);
				CHECK(fixture.f.deviceHost.fieldAt(fixture.device, 1) == before);
				gain->beginAmountGesture();
				gain->setAmount(0.5f);
				gain->endAmountGesture();
				CHECK(fixture.f.bridge.routeAmount(source, feathers::backplane::Destination::control(fixture.device, 0)) == 0.0f);
				CHECK_FALSE(gain->exposeToHost(&displaced));
				CHECK(fixture.f.deviceHost.hostSlotOf(fixture.device, 0).state != feathers::device::HostSlotStatus::State::Pinned);
			}
			CHECK(fixture.f.bridge.routeAmount(source, onto) == 0.25f);
			// A DEAF DEVICE'S BODY STILL SAYS WHAT IT SAID of its controls (one that hears its plugin adds what that offers now).
			std::vector<uint8_t> kept;
			feathers::device::ByteSink sink;
			sink.ctx = &kept;
			sink.write = [](void* ctx, const uint8_t* data, size_t n) {
				auto* out = static_cast<std::vector<uint8_t>*>(ctx);
				out->insert(out->end(), data, data + n);
			};
			REQUIRE(d->bodySaver()(storage, sink));
			dev::Body before;
			dev::Body after;
			REQUIRE(dev::parseBody(bytes.data(), bytes.size(), &before));
			REQUIRE(dev::parseBody(kept.data(), kept.size(), &after));
			CHECK((after.said.controls == before.said.controls) == deaf);
			// THE PLUGIN, WHERE IT IS HERE, STILL SOUNDS AT ITS OWN STATE AND ITS EDITOR STILL OPENS, marked as waiting for no pick.
			std::array<float, 64> l {};
			std::array<float, 64> r {};
			l.fill(0.5f);
			r.fill(0.5f);
			d->audio->processStereo(storage, l.data(), r.data(), 64);
			CHECK((l[0] != 0.5f) == !live.gone);
			CHECK(card->openButtonShown() == !live.gone);
			if (!live.gone) {
				pl::publishModDisplay(storage);
				probe::Report report;
				REQUIRE(probeOf(storage).queryModDisplay(rawPlugin(storage), probe::kGainParamId));
				probeOf(storage).report(rawPlugin(storage), &report);
				CHECK(((report.modRead[0].flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) != 0u) == !deaf);
				if (std::getenv("DISPLAY") != nullptr) {
					card->pressOpenForTest();
					CHECK(pl::editorInfo(storage).open);
					pl::closeEditor(storage);
					ui::releaseRetiredPluginWindows();
				}
			}
			(void)mod.arm(false);
			fixture.f.bridge.fxBodies().detach(fixture.device);
		}
		d->audio->destruct(storage);
		::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	}
	declare(0);
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	dev::forgetAllForTest();
}

TEST_CASE("param-mod-display in the synth's own fx lane: a route's reach reaches the plugin through the bridge's routeReach, and follows the source's polarity") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	feathers::ParamBridge& bridge = r.d->f.bridge;
	void* storage = r.inst->storage;
	// THE DEVICE'S HOST SERVICES AS THE LANE HANDS THEM: the reach answered by the gate the synth makes over this bridge (`ParamBridge::outerGateOver`).
	struct GateHost {
		feathers::device::OuterGate gate;
	} host { feathers::ParamBridge::outerGateOver(&bridge, r.d->device) };
	REQUIRE(host.gate.routeReach != nullptr);
	feathers::device::LeafServices services;
	services.host = &host;
	services.self = r.d->device;
	services.routeReach = [](void* h, feathers::DeviceInstanceId self, size_t control, float* lo, float* hi) {
		const auto& g = static_cast<GateHost*>(h)->gate;
		return g.routeReach(g.reachHost, self, control, lo, hi);
	};
	pl::kAudioOps.setHost(storage, services);
	// THE ROW'S MIRRORS, as the device's beat would write them: two bound, the gain modulatable.
	bridge.setDeviceControl(r.d->device, pl::kBoundControl, 2.0f);
	bridge.setDeviceControl(r.d->device, pl::kModMaskControl, 1.0f);

	// AN LFO IN THE STRIP, ROUTED AT 0.25 ONTO CONTROL 0 (the gain, 0..2): its Tab 1 rests unipolar, so the reach is 0 .. 0.25 of the range.
	const size_t lfoSlot = bridge.addRackDevice(feathers::mod::lfo::kTraits.tag);
	REQUIRE(lfoSlot != feathers::kNoPosition);
	const feathers::DeviceInstanceId lfo = bridge.rackDeviceAt(lfoSlot);
	const feathers::backplane::Source src = feathers::backplane::Source::output(lfo, 0);
	const feathers::backplane::Destination dst = feathers::backplane::Destination::control(r.d->device, pl::kFirstBank);
	bridge.setRouteAmount(src, dst, 0.25f);
	REQUIRE(bridge.routeAmount(src, dst) == 0.25f);
	pl::publishModDisplay(storage);
	const clap_plugin* plugin = static_cast<const feathers::hosting::ClapGuest*>(pl::hostedForTest(storage))->raw();
	const auto* ext = static_cast<const probe::Extension*>(plugin->get_extension(plugin, probe::kExtensionId));
	REQUIRE(ext != nullptr);
	const auto read = [&] {
		REQUIRE(ext->queryModDisplay(plugin, probe::kGainParamId));
		probe::Report rep;
		ext->report(plugin, &rep);
		return rep.modRead[0];
	};
	probe::ModRead gain = read();
	CHECK(gain.reachLoNorm == 0.0);
	CHECK(gain.reachHiNorm == doctest::Approx(0.25));
	CHECK(gain.reachHi == doctest::Approx(0.25 * (probe::kGainMax - probe::kGainMin)));
	CHECK(gain.hostControl == -1); // reserved: never the host's own numbering

	// THE LFO SWITCHED BIPOLAR (its own control, in the strip): the reach straddles the base, -0.25 .. +0.25.
	bridge.setDeviceControl(lfo, static_cast<size_t>(feathers::mod::lfo::Param::Bipolar), 1.0f);
	pl::publishModDisplay(storage);
	gain = read();
	CHECK(gain.reachLoNorm == doctest::Approx(-0.25));
	CHECK(gain.reachHiNorm == doctest::Approx(0.25));
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("mod-outputs in the synth's own fx lane: a route from an export, seen through the bridge's gate, keeps the plugin running, and stops when it goes") {
	PluginCardRig r(FEATHERS_CLAP_MOD_PATH, false);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	feathers::ParamBridge& bridge = r.d->f.bridge;
	void* storage = r.inst->storage;
	REQUIRE(pl::exportsOnMask(storage) == 0b11u); // the mod probe's two outputs, prefilled
	struct GateHost {
		feathers::device::OuterGate gate;
	} host { feathers::ParamBridge::outerGateOver(&bridge, r.d->device) };
	REQUIRE(host.gate.outputRouted != nullptr);
	feathers::device::LeafServices services;
	services.host = &host;
	services.self = r.d->device;
	services.outputRouted = [](void* h, feathers::DeviceInstanceId self, size_t output) {
		const auto& g = static_cast<GateHost*>(h)->gate;
		return g.outputRouted(g.reachHost, self, output);
	};
	pl::kAudioOps.setHost(storage, services);
	pl::kAudioOps.service(storage);
	CHECK_FALSE(pl::kAudioOps.holdsTail(storage));

	// A DEVICE AFTER IT IN THE LANE, with a control a route may reach: export 0 routed onto it.
	const size_t next = bridge.addFxDevice(feathers::fx::owltt::kTraits.tag);
	REQUIRE(next != feathers::kNoPosition);
	const feathers::DeviceInstanceId to = bridge.fxDeviceAt(next);
	size_t control = 0;
	while (control < feathers::fx::owltt::kDescriptor.params.size()
	       && !bridge.mayRoute(feathers::backplane::Source::output(r.d->device, 0), feathers::backplane::Destination::control(to, control))) {
		++control;
	}
	REQUIRE(control < feathers::fx::owltt::kDescriptor.params.size());
	const feathers::backplane::Source src = feathers::backplane::Source::output(r.d->device, 0);
	const feathers::backplane::Destination dst = feathers::backplane::Destination::control(to, control);
	bridge.setRouteAmount(src, dst, 0.5f);
	REQUIRE(bridge.routeAmount(src, dst) == 0.5f);
	pl::kAudioOps.service(storage);
	CHECK(pl::kAudioOps.holdsTail(storage));
	bridge.setRouteAmount(src, dst, 0.0f);
	pl::kAudioOps.service(storage);
	CHECK_FALSE(pl::kAudioOps.holdsTail(storage));
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("the Plugin card shows exactly its bound exports as output chips in a strip of its own") {
	PluginCardRig r(FEATHERS_CLAP_MOD_PATH, false);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	REQUIRE(pl::exportsOnMask(r.inst->storage) == 0b11u);
	(void)card->updateContent();
	CHECK(card->outputsShown() == 0b11u);
	// THE STRIP IS INSIDE THE CARD'S ONE SIZE: its chips take their row from the list, which ends above it.
	const float w = static_cast<float>(card->width());
	CHECK(card->laneHeightAt(w) == fittedCard(*card, pl::paramCount(r.inst->storage), false));
	CHECK(card->outputStripHeightAt(w) == ui::kCardOutputStripHeight);
	const ui::KnobList& list = card->listForTest();
	CHECK(list.y() + list.height() == doctest::Approx(static_cast<float>(card->height()) - ui::kCardOutputStripHeight - ui::PluginCard::kRowGap).epsilon(0.001));
	const visage::Bounds strip { 0.0f, 0.0f, w, ui::kCardOutputStripHeight };
	const std::vector<visage::Bounds> chips = ui::outputChipBoundsFor(pl::kDescriptor, strip, card->outputLabels(), card->outputsShown());
	REQUIRE(chips.size() == pl::kExportCount);
	for (size_t k = 0; k < chips.size(); ++k) {
		CAPTURE(k);
		CHECK((chips[k].width() > 0.0f) == (k < 2)); // shown: the two bound exports, and no other
	}
	// THE PROBE WITHOUT OUTPUTS: no chip, and no strip.
	PluginCardRig plain(FEATHERS_CLAP_PROBE_PATH, true);
	(void)plain.d->card->updateContent();
	CHECK(plain.d->card->outputsShown() == 0u);
	CHECK(plain.d->card->statusShown().empty());
	CHECK(plain.d->card->laneHeightAt(w) == fittedCard(*plain.d->card, pl::paramCount(plain.inst->storage), false));
	// AND NO SOURCE DOT, where the card with outputs has one.
	const auto dots = [](const ui::PluginCard& c) {
		const ui::FxCard::HeadLayout head = c.headLayout();
		return std::count_if(head.marks.begin(), head.marks.end(), [](const auto& m) { return std::string_view(m.what) == "source dot"; });
	};
	CHECK(dots(*card) == 1);
	CHECK(dots(*plain.d->card) == 0);
	const ui::KnobList& whole = plain.d->card->listForTest();
	CHECK(whole.y() + whole.height() == doctest::Approx(static_cast<float>(plain.d->card->height()) - ui::PluginCard::kRowGap).epsilon(0.001));
}

namespace {
/// THE PLUGIN DEVICE'S HOST SERVICES AS THE SYNTH'S LANE HANDS THEM, from the gate `ParamBridge::outerGateOver` makes: captions, reach and routed outputs.
struct LaneServices {
	feathers::device::OuterGate gate;
	feathers::device::LeafServices services;
	LaneServices(feathers::ParamBridge& bridge, feathers::DeviceInstanceId device) : gate(feathers::ParamBridge::outerGateOver(&bridge, device)) {
		services.host = this;
		services.self = device;
		services.setOutputCaptions = [](void* h, feathers::DeviceInstanceId self, std::span<const feathers::device::OutputCaption> c) {
			auto& g = static_cast<LaneServices*>(h)->gate;
			g.setOutputCaptions(g.captionHost, self, c);
		};
	}
};
} // namespace

TEST_CASE("the route list names a hosted plugin's export by the plugin's own output name, under the plugin's name, before and after rebinding") {
	PluginCardRig r(FEATHERS_CLAP_MOD_PATH, false);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	feathers::ParamBridge& bridge = r.d->f.bridge;
	void* storage = r.inst->storage;
	LaneServices lane(bridge, r.d->device);
	pl::kAudioOps.setHost(storage, lane.services);
	pl::kAudioOps.service(storage);
	const feathers::backplane::Source e0 = feathers::backplane::Source::output(r.d->device, 0);
	// THE ROUTE LIST'S ONE AUTHORITY (`modSourceName`): the plugin's name where a device's name stands, its place in the lane, and the output's own name.
	// (THE POSITION IS THE LANE'S: the fixture's lane already holds a device, so it is asked of the lane, not assumed.)
	const std::string where = " (FX " + std::to_string(r.d->slot + 1) + ") \xc2\xb7 ";
	CHECK(ui::modSourceName(bridge, e0) == "Feathers Test Probe" + where + "Ramp");
	REQUIRE(pl::bindExport(storage, 0, probe::kSwingOutputId));
	CHECK(ui::modSourceName(bridge, e0) == "Feathers Test Probe" + where + "Swing");
	// AND THE CARD'S CHIP READS THE SAME LABEL.
	(void)r.d->card->updateContent();
	const std::vector<std::string> labels = r.d->card->outputLabels();
	REQUIRE(labels.size() >= 2);
	CHECK(labels[0] == "Swing");
	CHECK(labels[1] == "Swing");
	pl::kAudioOps.setHost(storage, feathers::device::LeafServices {});
}

TEST_CASE("a hosted plugin's control that refuses the armed source says why in its tooltip: unbound, not modulatable, and its own export") {
	PluginCardRig r(FEATHERS_CLAP_MOD_PATH, false);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	feathers::ParamBridge& bridge = r.d->f.bridge;
	const size_t lfoSlot = bridge.addRackDevice(feathers::mod::lfo::kTraits.tag);
	REQUIRE(lfoSlot != feathers::kNoPosition);
	const feathers::backplane::Source lfo = feathers::backplane::Source::output(bridge.rackDeviceAt(lfoSlot), 0);
	const feathers::backplane::Source own = feathers::backplane::Source::output(r.d->device, 0);
	// THE ROW AS THE DEVICE MIRRORS IT: two controls bound, the first modulatable, the second not.
	bridge.setDeviceControl(r.d->device, pl::kBoundControl, 2.0f);
	bridge.setDeviceControl(r.d->device, pl::kModMaskControl, 1.0f);
	ui::ModState mod;
	ui::EditHistory history;
	ui::DeviceControl first(r.d->f.deviceHost, r.d->device, pl::kDescriptor, pl::kFirstBank, &mod, &history);
	ui::DeviceControl second(r.d->f.deviceHost, r.d->device, pl::kDescriptor, pl::kFirstBank + 1, &mod, &history);
	ui::DeviceControl third(r.d->f.deviceHost, r.d->device, pl::kDescriptor, pl::kFirstBank + 2, &mod, &history);
	// NOTHING ARMED: the declared tooltips, no refusal.
	CHECK(first.routeRefusal() == nullptr);
	CHECK(std::string(ui::tooltipOf(&first)) == pl::kDescriptor.params[pl::kFirstBank].tooltip);
	// AN LFO ARMED: the first takes it (its own tooltip), the second and third say why not.
	mod.focus(lfo);
	mod.arm(true);
	CHECK(first.routeRefusal() == nullptr);
	CHECK(std::string(ui::tooltipOf(&second)).find("does not allow") != std::string::npos);
	CHECK(std::string(ui::tooltipOf(&third)).find("bound to no parameter") != std::string::npos);
	// THE PLUGIN'S OWN EXPORT ARMED: the first, which would take any other source, refuses its own device's output, and says so.
	mod.focus(own);
	REQUIRE(first.routeRefusal() != nullptr);
	CHECK(std::string(ui::tooltipOf(&first)) == feathers::rack::ChainRecord::kSelfRouteRefusal);
	mod.arm(false);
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

TEST_CASE("level 3: a declared device wears the Plugin card with a row for each control the plugin has, which turns the device's own control and is offered to the host") {
	setGuest(FEATHERS_CLAP_PROBE_PATH);
	if (!registered()) {
		return;
	}
	namespace dev = feathers::fx::plugin::declared;
	feathers::hosting::Module module;
	std::string error;
	REQUIRE_MESSAGE(module.open(FEATHERS_CLAP_PROBE_PATH, error), error);
	const auto declare = reinterpret_cast<void (*)(uint32_t)>(module.symbol("feathers_probe_declare"));
	REQUIRE(declare != nullptr);
	declare(1);
	dev::forgetAllForTest();
	// A PATCH SAVED WITH A CONTROL THE PLUGIN NO LONGER HAS ("tone"), beside one it does.
	dev::Body body;
	body.pluginId = probe::kPluginId;
	body.name = "Declared Probe";
	feathers::hosting::Declaration::Control gone;
	gone.key = "tone";
	gone.name = "Tone";
	gone.max = 10.0;
	gone.def = 5.0;
	body.said.controls = { gone };
	std::vector<uint8_t> bytes;
	REQUIRE(dev::encodeBody(body, &bytes));
	const feathers::device::Tag tag = feathers::hosting::tagFor(probe::kPluginId);
	const std::string tagged(tag.begin(), tag.end());
	std::string why;
	const feathers::device::Descriptor* d = dev::learn(tagged.c_str(), bytes.data(), bytes.size(), &why);
	REQUIRE_MESSAGE(d != nullptr, why);
	void* storage = ::operator new(d->audio->stateBytes, std::align_val_t(d->audio->stateAlign));
	d->audio->construct(storage);
	d->audio->prepare(storage, 48000.0, 4096);
	REQUIRE(d->bodyLoader()(storage, bytes.data(), bytes.size()));
	{
		DynCardFixture<ui::PluginCard> fixture(d->traits.tag);
		fixture.f.bridge.fxBodies().attach(fixture.device, storage);
		ui::PluginCard* card = fixture.card;
		(void)card->updateContent();
		CHECK(card->descriptor() == d);
		ui::WidgetRegistry registry;
		CHECK(ui::hasCustomCard(*d));
		const std::unique_ptr<ui::FxCard> made = ui::makeCustomCard(fixture.f.deviceHost, registry, fixture.device, *d, nullptr);
		CHECK(dynamic_cast<ui::PluginCard*>(made.get()) != nullptr);
		CHECK(card->openButtonShown());
		CHECK(card->pinnedForTest() == nullptr); // nothing touched yet
		const auto width = static_cast<float>(card->width());
		card->setBounds(0, 0, card->width(), card->laneExtent(width));
		(void)card->updateContent();
		ui::KnobList& list = card->listForTest();
		// THE PLUGIN'S THREE, in its order, and not the one only the patch knows.
		REQUIRE(list.rowFor(2) != nullptr);
		CHECK(std::string(list.rowFor(0)->label()) == "Gain");
		CHECK(std::string(list.rowFor(1)->label()) == "Drive");
		CHECK(std::string(list.rowFor(2)->label()) == "Shape");
		// THEN WHAT THE PLUGIN DECLARES NO CONTROL FOR, under its own name and in its own words.
		REQUIRE(list.rowFor(3) != nullptr);
		CHECK(std::string(list.rowFor(3)->label()) == "Mode");
		CHECK(list.controlFor(3)->text() == "0.000");
		CHECK(list.contentHeight() == 4.0f * ui::KnobList::kPitch - ui::KnobList::kRowGap);
		CHECK(card->laneExtent(width) == fittedCard(*card, 4, false)); // the pinned row's place and the four rows, as the Plugin card's
		// A ROW TURNS THE DEVICE'S OWN CONTROL, in its own units, and says it in the declared words.
		feathers::device::Modulatable* drive = list.controlFor(1);
		REQUIRE(drive != nullptr);
		CHECK(drive->value() == doctest::Approx(0.25));
		drive->beginGesture();
		drive->setValue(0.75);
		drive->endGesture();
		CHECK(fixture.f.deviceHost.fieldAt(fixture.device, 1) == 0.75f);
		fixture.f.deviceHost.setField(fixture.device, 2, 2.0f);
		(void)card->updateContent();
		CHECK(list.controlFor(2)->text() == "Fold");
		// AND IS OFFERED TO THE HOST AS ANY DEVICE'S CONTROL IS.
		const auto status = list.controlFor(0)->hostSlot();
		CHECK(status.state == fixture.f.deviceHost.hostSlotOf(fixture.device, 0).state);
		CHECK(status.canExpose);
		// THE ROW LAST TURNED IS PINNED above the list.
		REQUIRE(card->pinnedForTest() != nullptr);
		CHECK(std::string(card->pinnedForTest()->label()) == "Drive");
		list.controlFor(0)->beginGesture();
		list.controlFor(0)->endGesture();
		(void)card->updateContent();
		CHECK(std::string(card->pinnedForTest()->label()) == "Gain");
		// "IN USE" leaves the rows something stands on, and the pinned row alone.
		static uint32_t standing = 0; // bit k: something stands on field k
		standing = 0;
		feathers::device::LeafServices services;
		services.controlUse = [](void*, feathers::DeviceInstanceId, size_t field) -> uint32_t {
			return ((standing >> field) & 1u) != 0u ? feathers::device::kControlRouted : 0u;
		};
		d->audio->setHost(storage, services);
		ui::SwitchChip* chip = card->inUseForTest();
		REQUIRE(chip != nullptr);
		CHECK(chip->x() + chip->width() <= card->enableBounds().x());
		const auto press = [&] {
			chip->onMouseDown().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
			chip->onMouseUp().callback(at(chip->width() * 0.5f, chip->height() * 0.5f));
			(void)card->updateContent();
		};
		press();
		CHECK(list.rowFor(0) == nullptr);
		CHECK(card->laneExtent(width) == fittedCard(*card, 0, true));
		standing = 0b100u;
		(void)card->updateContent();
		REQUIRE(list.rowFor(0) != nullptr);
		CHECK(std::string(list.rowFor(0)->label()) == "Shape");
		CHECK(list.rowFor(1) == nullptr);
		CHECK(list.controlFor(0)->text() == "Fold");
		CHECK(std::string(card->pinnedForTest()->label()) == "Gain");
		CHECK(card->laneExtent(width) == fittedCard(*card, 1, false));
		press();
		REQUIRE(list.rowFor(2) != nullptr);
		CHECK(std::string(list.rowFor(0)->label()) == "Gain");
		d->audio->setHost(storage, feathers::device::LeafServices {});
		// ITS EDITOR OPENS IN OUR KIND OF WINDOW, as any hosted plugin's does: the head names it, its square is this device's enable and its marks open the
		// lane's menu for the card.
		CHECK(static_cast<bool>(card->onWindowMenu));
		if (std::getenv("DISPLAY") != nullptr) {
			int menus = 0;
			card->onWindowMenu = [&menus](const ui::SlotMenuOrigin&) { ++menus; };
			card->pressOpenForTest();
			const feathers::hosting::PluginFrame* frame = pl::frameForTest(storage);
			REQUIRE(frame != nullptr);
			ui::ExpandedPanel* panel = ui::pluginWindowFacts(frame).panel;
			REQUIRE(panel != nullptr);
			CHECK(panel->title() == card->nameShown());
			const auto push = [&](visage::Bounds b) {
				panel->onMouseDown().callback(at(b.x() + b.width() * 0.5f, b.y() + b.height() * 0.5f));
				panel->onMouseUp().callback(at(b.x() + b.width() * 0.5f, b.y() + b.height() * 0.5f));
			};
			REQUIRE(panel->enableBounds().width() > 0.0f);
			push(panel->enableBounds());
			CHECK(fixture.f.deviceHost.fieldAt(fixture.device, static_cast<size_t>(d->traits.enableControl)) == 0.0f);
			push(panel->enableBounds());
			CHECK(fixture.f.deviceHost.fieldAt(fixture.device, static_cast<size_t>(d->traits.enableControl)) == 1.0f);
			REQUIRE(panel->menuBounds().width() > 0.0f);
			push(panel->menuBounds());
			CHECK(menus == 1);
			pl::closeEditor(storage);
			ui::releaseRetiredPluginWindows();
		}
		fixture.f.bridge.fxBodies().detach(fixture.device);
	}
	d->audio->destruct(storage);
	::operator delete(storage, std::align_val_t(d->audio->stateAlign));
	declare(0);
	dev::forgetAllForTest();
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

TEST_CASE("an Oscillator in a lane that runs down: a change of Kind re-measures its card at once (Basic Shapes, Wavetable, Sub and back), the card is as tall as it needs, holds all its controls, and the card below starts after it") {
	namespace fsrc = feathers::fx::fmsource;
	HeldChain held;
	held.bridge().prepare(48000.0, 512);
	ui::WidgetRegistry registry;
	ui::ModState mod;
	ui::EditHistory history;
	ui::ChainColumn column(held.bridge(), registry, mod, history, nullptr);
	column.setBounds(0, 0, static_cast<int>(ui::FxLaneRail::kWidth), 1400);
	const DeviceInstanceId osc = column.addDevice(fsrc::kTraits.tag);
	const DeviceInstanceId below = column.addDevice(feathers::fx::filter::kTraits.tag);
	REQUIRE(osc != feathers::kNoInstance);
	REQUIRE(below != feathers::kNoInstance);
	held.bridge().drain();
	(void)column.updateCards();
	(void)column.updateCards();
	auto* card = dynamic_cast<ui::FmSourceCard*>(column.cardOf(osc));
	REQUIRE(card != nullptr);
	const ui::FxCard* next = column.cardOf(below);
	REQUIRE(next != nullptr);
	CHECK(card->laneAxis() == ui::FxCard::LaneAxis::Vertical);
	// 0 Basic Shapes, 3 Wavetable, 2 Sub, 3, 1 Noise, 0: every switch, up and down.
	float lastHeight = card->height();
	for (const int kind : { 0, 3, 2, 3, 1, 0 }) {
		CAPTURE(kind);
		held.bridge().setField(osc, static_cast<size_t>(fsrc::Param::Kind), static_cast<float>(kind));
		held.bridge().drain();
		(void)column.updateCards(); // ONE tick: the lane must have followed by the end of it
		const float needed = card->openHeightFor(kind);
		CHECK(card->laneHeight() == doctest::Approx(needed).epsilon(1.0e-4));
		CHECK(card->height() == doctest::Approx(needed).epsilon(1.0e-4)); // the lane's slot is the card's need
		CHECK(next->y() >= card->y() + card->height() - 0.5f); // the card below starts after it
		for (const visage::Frame* c : card->children()) {
			if (c->isVisible() && c->height() > 0.0f) {
				CHECK(c->bounds().bottom() <= card->height() + 0.5f); // no control past the card's edge
			}
		}
		if (kind == 3) {
			CHECK(card->height() > lastHeight - 0.5f);
		}
		lastHeight = card->height();
	}
}
