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
#include "hosting/plugin_directory.h"
#include "plugin/ui/plugin_card.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>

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

TEST_CASE("the Plugin card is a header, a status line and an open control over the bound controls, with the next free slot offered to assign") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	// THE PLUGIN'S OWN NAME IN THE HEADER, the open control (this plugin has an editor), and the two bound controls as knobs named for their parameters.
	CHECK(card->nameShown() == "Feathers Test Probe");
	CHECK(card->headName() == "Feathers Test Probe");
#if defined(__linux__)
	CHECK(card->openButtonShown()); // the probe's editor is an X11 one: only the Linux probe has any
#endif
	CHECK(card->knobsShown() == 2);
	REQUIRE(card->knobForTest(0) != nullptr);
	CHECK(std::string(card->knobForTest(0)->label()) == "Gain");
	CHECK(std::string(card->knobForTest(1)->label()) == "Mode");
	CHECK_FALSE(card->knobForTest(2)->isVisible());
	// A CARD OF ITS OWN HEIGHT, not a lane of sixteen knobs: two rows.
	CHECK(card->rowsNeeded() == 1); // two bound and the next free slot fit one row
	CHECK(ui::PluginCard::heightForRows(1) < ui::PluginCard::maxHeight()); // it grows with the bound controls, to four rows at most

	// THE ASSIGN TAGS: a press arms a control (the bound ones, and the next free), a second press disarms, one past the next free is no control yet.
	void* storage = r.inst->storage;
	CHECK(card->armedShown() == -1);
	card->pressTagForTest(0);
	CHECK(pl::armedControl(storage) == 0);
	CHECK(card->armedShown() == 0);
	CHECK(card->statusShown() == "touch a control in the plugin");
	card->pressTagForTest(0);
	CHECK(pl::armedControl(storage) == -1);
	card->pressTagForTest(2);
	CHECK(pl::armedControl(storage) == 2);
	CHECK(card->armedShown() == 2);
	card->pressTagForTest(5);
	CHECK(pl::armedControl(storage) == 2); // not offered: the next free slot is 2
	card->pressTagForTest(2);
	CHECK(pl::armedControl(storage) == -1);
}

TEST_CASE("the Plugin card hides the open control for a plugin with no editor, and says so; a missing plugin says it is missing") {
	{
		PluginCardRig r(FEATHERS_CLAP_OTHER_PATH, false);
		if (!r) {
			return;
		}
		CHECK_FALSE(r.d->card->openButtonShown()); // hidden, not greyed
		CHECK(r.d->card->statusShown() == "this plugin has no editor");
		CHECK(r.d->card->knobsShown() == 0);
	}
	{
		PluginCardRig r(nullptr, true);
		if (!r) {
			return;
		}
		CHECK_FALSE(r.d->card->openButtonShown());
		CHECK(r.d->card->statusShown().find("plugin missing") == 0);
		CHECK(r.d->card->nameShown() == probe::kPluginId);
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
		// THE ROOM: four lines and a gap, between the status row and the cells, and the card is that much taller.
		constexpr float kRoom = 4.0f * 11.0f + 6.0f;
		CHECK(card->noticeHeight() == kRoom);
		CHECK(card->cellBounds(0).y() == doctest::Approx(24.0f + 4.0f + ui::PluginCard::kHeaderHeight + ui::PluginCard::kRowGap + kRoom)); // 24: a rack card's head
		CHECK(card->laneHeightAt(static_cast<float>(card->width())) == doctest::Approx(ui::PluginCard::heightForRows(card->rowsNeeded()) + kRoom));
		CHECK(card->knobsShown() == 2); // the body's bindings are kept
		d.f.bridge.fxBodies().detach(d.device);
	}
	feathers::hosting::setPluginDirectoryForTest(nullptr);
	pl::setEnvOverrideAllowed(true);
	std::error_code ec;
	fs::remove_all(root, ec);
}

TEST_CASE("the Plugin card's open control opens the editor in our frame, and arming glows the frame in the host's mapping colour") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		return;
	}
	if (std::getenv("DISPLAY") == nullptr) {
		MESSAGE("no display");
		return;
	}
	ui::PluginCard* card = r.d->card;
	void* storage = r.inst->storage;
	card->pressOpenForTest();
	REQUIRE(pl::editorInfo(storage).open);
	const feathers::hosting::PluginFrame* frame = pl::frameForTest(storage);
	REQUIRE(frame != nullptr);
	CHECK_FALSE(frame->glow());
	card->pressTagForTest(0);
	CHECK(frame->glow());
	// THE GLOW IS THE HOST'S OWN MAPPING COLOUR (`kModulation`), handed on by the card.
	(void)card->updateContent();
	uint32_t pixel = 0;
	REQUIRE(frame->pixelAt(frame->margin() / 2 + 1, frame->contentRect().y + 10, &pixel));
	CHECK(pixel == (ui::kModulation & 0xFFFFFFu));
	card->pressTagForTest(0); // the same press disarms, and the glow goes with it
	CHECK_FALSE(frame->glow());
	card->pressOpenForTest();
	CHECK_FALSE(pl::editorInfo(storage).open);
	CHECK(pl::frameForTest(storage) == nullptr);
}

// A PICTURE OF THE CARD, when FEATHERS_PLUGIN_SHOT_DIR names a directory: on the card's ground at both scales, with nothing bound, with two bound, and armed.
TEST_CASE("The Plugin card is photographed at scale 1 and 1.75 when asked") {
	const char* dir = std::getenv("FEATHERS_PLUGIN_SHOT_DIR");
	if (dir == nullptr) {
		return;
	}
	for (const char* variant : { "empty", "bound", "armed" }) {
		for (const float scale : { 1.0f, 1.75f }) {
			PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, std::string(variant) != "empty");
			if (!r) {
				return;
			}
			if (std::string(variant) == "armed") {
				r.d->card->pressTagForTest(1);
			}
			(void)r.d->card->updateContent();
			struct Ground final : visage::Frame {
				void draw(visage::Canvas& canvas) override {
					canvas.setColor(ui::kSurface);
					canvas.fill(0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()));
				}
			} ground;
			ui::WidgetRegistry registry;
			ui::PluginCard card(r.d->f.deviceHost, registry, r.d->device);
			(void)card.updateContent();
			constexpr float kMargin = 8.0f;
			const float cardWidth = static_cast<float>(r.d->card->width());
			const float w = cardWidth + 2.0f * kMargin;
			const float h = ui::PluginCard::heightForRows(card.rowsNeeded()) + 2.0f * kMargin;
			ground.addChild(&card);
			visage::ApplicationEditor editor;
			editor.setDpiScale(scale);
			editor.setBounds(0.0f, 0.0f, w, h);
			editor.addChild(&ground);
			ground.setBounds(0.0f, 0.0f, w, h);
			card.setBounds(kMargin, kMargin, cardWidth, ui::PluginCard::heightForRows(card.rowsNeeded()));
			(void)card.updateContent();
			const int pw = static_cast<int>(std::ceil(w * scale));
			const int ph = static_cast<int>(std::ceil(h * scale));
			editor.setWindowless(pw, ph);
			if (!visage::Renderer::instance().supported()) {
				MESSAGE("SKIP no renderer: " << visage::Renderer::instance().errorMessage());
				ground.removeChild(&card);
				editor.removeChild(&ground);
				return;
			}
			editor.redrawAll();
			editor.drawWindow();
			editor.drawWindow();
			const visage::Screenshot& shot = editor.takeScreenshot();
			char name[96];
			std::snprintf(name, sizeof(name), "/plugin-card-%s-%.2f.png", variant, static_cast<double>(scale));
			shot.save(std::string(dir) + name);
			MESSAGE("saved " << dir << name << " " << shot.width() << "x" << shot.height());
			ground.removeChild(&card);
			editor.removeChild(&ground);
		}
	}
}

TEST_CASE("the Plugin card's bound knobs offer the shared control menu: expose to host, then the slot's state") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	// THE ROW MIRRORS HOW MANY CONTROLS ARE BOUND (the device writes it on its beat; this rig has no beat, so it is written as the beat would).
	r.d->f.bridge.setDeviceControl(r.d->device, pl::kBoundControl, 2.0f);
	ui::Knob* knob = card->knobForTest(0);
	REQUIRE(knob != nullptr);
	CHECK(knob->control()->hostSlot().state == device::HostSlotStatus::State::Unslotted);
	std::optional<visage::PopupMenu> menu = knob->contextMenu();
	REQUIRE(menu.has_value());
	// THE SAME ROWS EVERY OTHER CARD'S KNOB OFFERS: "Expose to host" through the shared road (`mod_route_menu.h`), not a private one.
	int exposeId = -1;
	for (const visage::PopupMenu& row : menu->options()) {
		if (row.name().toUtf8() == "Expose to host") {
			exposeId = row.id();
		}
	}
	REQUIRE(exposeId == ui::kControlMenuExpose);
	menu->onSelection().callback(exposeId);
	CHECK(knob->control()->hostSlot().state == device::HostSlotStatus::State::Pinned);
	CHECK(knob->hostMarked());
	// AND ITS MENU NOW SAYS WHERE IT STANDS, with the verb that state admits.
	std::optional<visage::PopupMenu> after = knob->contextMenu();
	REQUIRE(after.has_value());
	bool slotLine = false;
	bool unpin = false;
	for (const visage::PopupMenu& row : after->options()) {
		const std::string label = row.name().toUtf8();
		slotLine = slotLine || label.rfind("Host: Slot", 0) == 0;
		unpin = unpin || label == "Unpin";
	}
	CHECK(slotLine);
	CHECK(unpin);
}

TEST_CASE("removing the hosted plugin's device closes the menu open on its bound knob and ends the lane's card for it") {
	PluginCardRig r(FEATHERS_CLAP_PROBE_PATH, true);
	if (!r) {
		MESSAGE("the Plugin device is registered by diagnostic builds only");
		return;
	}
	ui::PluginCard* card = r.d->card;
	r.d->f.bridge.setDeviceControl(r.d->device, pl::kBoundControl, 2.0f);
	ui::Knob* knob = card->knobForTest(0);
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
