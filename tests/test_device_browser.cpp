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

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <random>
#include "doctest.h"

#include "plugin/device_registry.h"
#include "fx/drum/drum_types.h"
#include "fx/eq/eq_types.h"
#include "rack/device_browser.h"
#include "device/device_groups.h"
#include "hosting/hosting_prefs.h"
#include "plugin/editor_prefs.h"
#include "plugin/ui/device_menu.h"
#include "plugin/ui/plugin_offer.h"

#include <clap/clap.h>

#include <array>
#include <cstdlib>
#include <unistd.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <cstring>
#include <string>

using namespace feathers;

namespace {

size_t totalEntries(const std::vector<rack::BrowserGroup>& groups) {
	size_t n = 0;
	for (const auto& g : groups) {
		n += g.entries.size();
	}
	return n;
}

bool lists(const std::vector<rack::BrowserGroup>& groups, const char* tag) {
	for (const auto& g : groups) {
		for (const auto& e : g.entries) {
			if (std::strcmp(e.deviceTag, tag) == 0) {
				return true;
			}
		}
	}
	return false;
}

} // namespace

TEST_CASE("every device this build can run is offered exactly once") {
	const auto groups = rack::browseDevices(kDevices);
	size_t runnable = 0;
	for (const device::Descriptor& d : kDevices) {
		// A DEVICE THE RACK RUNS BUT NO ADD MENU OFFERS (the hosted Plugin) is not in the browser.
		if ((d.audio != nullptr || d.mod != nullptr) && !device::unlistedInAddMenus(d)) {
			++runnable;
		}
	}
	REQUIRE(runnable > 0);
	REQUIRE(totalEntries(groups) == runnable);

	// EXACTLY ONCE, which is what grouping by the FIRST tag buys. The MSEG declares three tags; listing
	// it under all of them would make picking the same device twice look like picking two.
	for (const device::Descriptor& d : kDevices) {
		if ((d.audio == nullptr && d.mod == nullptr) || device::unlistedInAddMenus(d)) {
			continue;
		}
		size_t seen = 0;
		for (const auto& g : groups) {
			for (const auto& e : g.entries) {
				if (std::strcmp(e.deviceTag, d.traits.tag) == 0) {
					++seen;
				}
			}
		}
		CAPTURE(d.traits.name);
		REQUIRE(seen == 1);
	}
}

TEST_CASE("a device the rack cannot run is not offered") {
	// THE HONESTY RULE APPLIED TO A LIST. An entry that cannot be added is a control offering
	// something it cannot do, and it fails in the worst way: the click looks like it worked and
	// nothing appears. `feathers_clap.cpp` makes the same refusal in its own enumeration.
	const std::array<device::Descriptor, 1> inert { device::Descriptor {
		.traits = device::Traits { "ZZZZ", "Inert", false, false },
		.params = {},
		.outputs = {},
	} };
	REQUIRE(inert[0].audio == nullptr);
	REQUIRE(inert[0].mod == nullptr);
	REQUIRE(rack::browseDevices(inert).empty());
}

TEST_CASE("modulators are offered too, and grouped away from the effects") {
	const auto groups = rack::browseDevices(kDevices);
	REQUIRE(lists(groups, mod::dahdsr::kTraits.tag));
	REQUIRE(lists(groups, mod::mseg::kTraits.tag));

	// The envelope and the filter must not land in the same group — a browser that put them together
	// would be grouping by nothing.
	std::string envGroup, filterGroup;
	for (const auto& g : groups) {
		for (const auto& e : g.entries) {
			if (std::strcmp(e.deviceTag, mod::dahdsr::kTraits.tag) == 0) {
				envGroup = g.name;
			}
			if (std::strcmp(e.deviceTag, fx::filter::kTraits.tag) == 0) {
				filterGroup = g.name;
			}
		}
	}
	REQUIRE_FALSE(envGroup.empty());
	REQUIRE_FALSE(filterGroup.empty());
	REQUIRE(envGroup != filterGroup);
}

TEST_CASE("a device that declares no category lands in Other rather than vanishing") {
	static const char* const kNames[] = { "x" };
	const std::array<device::Descriptor, 1> untagged { device::Descriptor {
		.traits = device::Traits { "UNTG", "Untagged", false, false },
		.params = {},
		.outputs = {},
		.audio = fx::filter::kDescriptor.audio, // borrowed only so it counts as runnable
	} };
	(void)kNames;
	const auto groups = rack::browseDevices(untagged);
	REQUIRE(groups.size() == 1);
	REQUIRE(groups[0].name == "Other");
	REQUIRE(groups[0].entries.size() == 1);
}

TEST_CASE("every offered entry names a device the registry can actually resolve") {
	// A row whose tag resolved to nothing would be a row that adds nothing when picked — the same
	// failure as offering an unrunnable device, arriving through a typo instead of a declaration.
	for (const auto& g : rack::browseDevices(kDevices)) {
		for (const auto& e : g.entries) {
			CAPTURE(e.name);
			REQUIRE(e.deviceTag != nullptr);
			REQUIRE(deviceForTag(e.deviceTag) != nullptr);
		}
	}
}

TEST_CASE("the browser's groups are the categories, in category order, devices alphabetical") {
	// THE SAME TAXONOMY AS EVERY POPUP ADD MENU, as values: the rack can run every registered device,
	// so every heading is here, in order.
	const auto groups = rack::browseDevices(kDevices);
	std::vector<std::string> names;
	for (const auto& g : groups) {
		names.push_back(g.name);
	}
	CHECK(names
	      == std::vector<std::string> { "Filter & EQ", "Dynamics", "Drive & Colour", "Time & Space", "Pitch",
	                                    "Rhythm & Glitch", "Modulation FX", "Utility", "Modulators", "Note FX", "Oscillators", "Containers" });
	for (const auto& g : groups) {
		if (g.name == "Time & Space") {
			REQUIRE(g.entries.size() == 5);
			CHECK(std::string(g.entries[0].name) == "Delay");
			CHECK(std::string(g.entries[1].name) == "Featherverb");
			CHECK(std::string(g.entries[2].name) == "Marble Run");
			CHECK(std::string(g.entries[3].name) == "Murmuration");
			CHECK(std::string(g.entries[4].name) == "Pond");
		}
	}
}

//------------------------------------------------------------------------------------------------//
// CATEGORIES — the first level of every add menu.                                              //
//------------------------------------------------------------------------------------------------//

TEST_CASE("every registered device files under the category it was assigned") {
	// THE TAXONOMY AS DECIDED, written out by NAME — a value table, not "has some category".
	// A device filed under the wrong heading fails here naming itself; a device registered with none
	// cannot reach this line (device_registry.h's static_assert), and a new device not in this table
	// fails the count check below until somebody decides on it.
	struct Ruled {
		const char* name;
		device::Category category;
	};
	static constexpr Ruled kRuled[] = {
		{ "Filter", device::Category::FilterEq },       { "Drawn", device::Category::FilterEq },
		{ "OWLTT", device::Category::Dynamics },        { "Shaper", device::Category::DriveColour },
		{ "Eroder", device::Category::DriveColour },    { "Delay", device::Category::TimeSpace },
		{ "Featherverb", device::Category::TimeSpace }, { "Pitch", device::Category::Pitch },
		// MURMURATION (2026-12-22): a granular delay underneath, each bird reading the buffer at its own lag — Time & Space.
		{ "Murmuration", device::Category::TimeSpace },
		// POND (2026-12-22): a modal surface the input rings and two floats read — a resonant space, like a plate.
		{ "Pond", device::Category::TimeSpace },
		// MARBLE RUN (2026-12-23): a bouncing-ball stutter, each landing a replay of the slice its marble carries — Time & Space.
		{ "Marble Run", device::Category::TimeSpace },
		// CANDLE (2026-12-24): the spectrum melts down in pitch, and a tape stop — the wax and the tape both fall in pitch.
		{ "Wax", device::Category::Pitch },
		{ "SKLITTER", device::Category::RhythmGlitch }, { "Automod", device::Category::ModulationFx },
		{ "Waypoint", device::Category::FilterEq }, { "Bus Utility", device::Category::Utility },
		{ "Harm", device::Category::Oscillators },       { "Chain", device::Category::Containers },
		{ "Rack", device::Category::Containers },
		// BACKLOG NW (2026-10-26): Sidechain Inject is a utility, it routes a signal into the chain and does not shape one.
		{ "Sidechain Inject", device::Category::Utility },
		{ "LFO", device::Category::Modulators },        { "MSEG", device::Category::Modulators },
		{ "DAHDSR", device::Category::Modulators },     { "Tracker", device::Category::Modulators },
		{ "Note Expressions", device::Category::Modulators },
		// Decided 2026-09-25: COMP under Dynamics, CLIP under Drive & Colour.
		{ "Compressor", device::Category::Dynamics },   { "Clipper", device::Category::DriveColour },
		// THE TRANSIENT SHAPER (dubstep-fx): a dynamics tool on the signal's own envelope, beside OWLTT and the Compressor.
		{ "Transient Shaper", device::Category::Dynamics },
		// MACRO MODULATION (2026-09-25, at the macro-mod merge): both are
		// modulators — MACROS is four hand-set sources, MATH combines two.
		{ "Macros", device::Category::Modulators },     { "Math", device::Category::Modulators },
		// The macros modulator at a count of one and of eight: modulators like Macros.
		{ "Macro 1", device::Category::Modulators },    { "Macros 8", device::Category::Modulators },
		// THE SMOOTH SHAPER: beside the Shaper under Drive & Colour — confirmed.
		{ "Smooth Shaper", device::Category::DriveColour },
		{ "EQ", device::Category::FilterEq },
		// RESONATE (2026-09-25, PROPOSED, not yet confirmed): a resonator is a
		// filter — the input convolved with the string's shape — beside Filter, Drawn and Waypoint.
		{ "Resonate", device::Category::FilterEq },
		// THE DISPERSER (2026-09-25): an allpass cascade is a phaser without its LFO, and the phaser's
		// family is Modulation FX. The implementer's pick, KEPT.
		{ "Owlpass", device::Category::ModulationFx },
		// THE PHASER/FLANGER (2026-10-03): the category the approved plan names. Its name is a working title
		// (`phaser_types.h`'s `kDeviceName`), read from there.
		{ fx::phaser::kDeviceName, device::Category::ModulationFx },
		// THE CHORUS: Chorus, Ensemble and Wide share the phaser's family.
		{ "Chorus", device::Category::ModulationFx },
		// THE STEREO TOOL (backlog KU, 2026-10-04): a modulator — the design names it one, beside Math.
		{ "Stereo Tool", device::Category::Modulators },
		{ "Twin Field", device::Category::Modulators },
		{ "Spectral", device::Category::FilterEq },
		// NOISE (backlog MZ, 2026-10-17): beside Harm, the other "one device for a named job" that adds to what passes.
		// The implementer's pick, not yet confirmed.
		{ "Noise", device::Category::Utility },
		// RANDOM TRIGGER (backlog NA (a), 2026-10-17): a modulator, NOISE's impulses as events.
		{ "Random Trigger", device::Category::Modulators },
		// SAMPLE & HOLD (backlog MW, 2026-10-17): a modulator, beside the LFO whose Time Base it shares.
		{ "Sample & Hold", device::Category::Modulators },
		// THE STEP SEQUENCER (backlog MX, 2026-10-17): a modulator, beside the LFO and the MSEG.
		{ "Step Seq", device::Category::Modulators },
		// THE FOLLOWER (backlog MY, 2026-10-17): a modulator, as the backlog files it (MU's table stakes).
		{ "Follower", device::Category::Modulators },
		// THE ARP AND PATTERN (2026-11-04): Note FX — a 'note' category, so Pattern and Arp do not ride along with the modulators.
		{ "Arp", device::Category::Notes },
		{ "Pattern", device::Category::Notes },
		// THE DRUM (a generator): it makes sound of its own from notes and adds it to what comes in, so it files under Oscillators, not under a
		// Note FX (it is heard) or Rhythm & Glitch (which shapes what passes).
		{ "Drum", device::Category::Oscillators },
		// STEREO BALANCE: a corrective level tool on the signal, beside OWLTT and the Compressor.
		{ "Wide Center", device::Category::Dynamics },
		// THE HOSTED PLUGIN: a utility on the signal, in no add menu (it does nothing until a plugin file is named).
		{ "Plugin", device::Category::Utility },
		// ONE FM SLOT'S OSCILLATOR, the first device of an FM slot's chain.
		{ "Oscillator", device::Category::Oscillators },
		// THE HOLDER OF AN FM ENGINE'S FOUR SLOT CHAINS.
		{ "FM", device::Category::Oscillators },
		// ONE AUDIO FILE PLAYED PER VOICE AT THE NOTE'S PITCH: a sound-maker, the Oscillator's neighbour.
		{ "Sampler", device::Category::Oscillators },
		// THE SAMPLER AS THE SYNTH'S ENGINE: the root chain's source the Engine menu seats, the FM Rack's sibling.
		{ "Sampler Engine", device::Category::Oscillators },
		// ONE FM SLOT'S SOUND-MAKER READING A BUILT-IN TABLE: the Oscillator's sibling.
	};
	size_t matched = 0;
	for (const device::Descriptor& d : kDevices) {
		const std::string name = d.traits.name;
		CAPTURE(name);
		CHECK(d.category != device::Category::None);
		const Ruled* ruled = nullptr;
		for (const Ruled& r : kRuled) {
			if (name == r.name) {
				ruled = &r;
			}
		}
		REQUIRE_MESSAGE(ruled != nullptr, "a registered device the taxonomy has no category for");
		CHECK(std::string(device::categoryName(d.category)) == std::string(device::categoryName(ruled->category)));
		++matched;
	}

	CHECK(matched == std::size(kRuled));
}

TEST_CASE("groupByCategory files every offered device exactly once, headings in order, names alphabetical") {
	std::vector<const device::Descriptor*> offered;
	for (const device::Descriptor& d : kDevices) {
		if (!device::unlistedInAddMenus(d)) {
			offered.push_back(&d);
		}
	}
	const std::vector<device::CategoryGroup> groups = device::groupByCategory(offered);

	// EVERY INDEX ONCE: none missing, none twice.
	std::vector<int> seen(offered.size(), 0);
	for (const auto& g : groups) {
		for (const size_t i : g.members) {
			REQUIRE(i < offered.size());
			++seen[i];
			// AND UNDER ITS OWN HEADING.
			CHECK(offered[i]->category == g.category);
		}
	}
	for (size_t i = 0; i < seen.size(); ++i) {
		CAPTURE(offered[i]->traits.name);
		CHECK(seen[i] == 1);
	}
	// HEADINGS IN DECLARATION ORDER, each once, none empty — and every one the registry uses is here.
	const std::vector<std::string> expected = { "Filter & EQ",     "Dynamics",      "Drive & Colour",
		                                        "Time & Space",    "Pitch",         "Rhythm & Glitch",
		                                        "Modulation FX",   "Utility",       "Modulators",      "Note FX",
		                                        "Oscillators",     "Containers" };
	std::vector<std::string> headings;
	for (const auto& g : groups) {
		headings.emplace_back(device::categoryName(g.category));
		CHECK_FALSE(g.members.empty());
	}
	CHECK(headings == expected);
	// NAMES INSIDE A HEADING, as read: the two with more than two members, spelled out.
	const auto namesOf = [&](device::Category c) {
		std::vector<std::string> out;
		for (const auto& g : groups) {
			if (g.category == c) {
				for (const size_t i : g.members) {
					out.emplace_back(offered[i]->traits.name);
				}
			}
		}
		return out;
	};
	CHECK(namesOf(device::Category::Modulators)
	      == std::vector<std::string> { "DAHDSR", "Follower", "LFO", "Macro 1", "Macros", "Macros 8", "Math", "MSEG", "Note Expressions", "Random Trigger", "Sample & Hold", "Step Seq", "Stereo Tool", "Tracker", "Twin Field" });
	CHECK(namesOf(device::Category::Notes) == std::vector<std::string> { "Arp", "Pattern" });
	CHECK(namesOf(device::Category::Oscillators) == std::vector<std::string> { "Drum", "FM", "Harm", "Oscillator", "Sampler Engine" }); // the Sampler device is unlisted (`kUnlistedTags`): the add menus offer "Sampler" as the Oscillator set to Sample (`device_shortcuts.h`)
	CHECK(namesOf(device::Category::Utility) == std::vector<std::string> { "Bus Utility", "Noise", "Sidechain Inject" });
	CHECK(namesOf(device::Category::FilterEq) == std::vector<std::string> { "Drawn", "EQ", "Filter", "Resonate", "Spectral", "Waypoint" });
}

TEST_CASE("groupByCategory omits a category nothing in the offer belongs to, and files a guest's None last") {
	const device::Descriptor guest {
		.traits = device::Traits { "GST1", "Guest", false, false },
		.params = {},
		.outputs = {},
		.audio = fx::filter::kDescriptor.audio,
	};
	// A LANE THAT OFFERS THREE DEVICES FROM TWO CATEGORIES, plus one that declared nothing.
	const std::vector<const device::Descriptor*> offered = { &fx::delay::kDescriptor, &guest,
		                                                     &fx::filter::kDescriptor, &fx::drawn::kDescriptor };
	const auto groups = device::groupByCategory(offered);
	REQUIRE(groups.size() == 3);
	CHECK(groups[0].category == device::Category::FilterEq);
	CHECK(groups[0].members == std::vector<size_t> { 3, 2 }); // Drawn, Filter
	CHECK(groups[1].category == device::Category::TimeSpace);
	CHECK(groups[1].members == std::vector<size_t> { 0 });
	CHECK(groups[2].category == device::Category::None);
	CHECK(std::string(device::categoryName(groups[2].category)) == "Other");
	CHECK(groups[2].members == std::vector<size_t> { 1 });

	CHECK(device::groupByCategory(std::vector<const device::Descriptor*> {}).empty());
}

TEST_CASE("kDevices keeps the order the registry had when devices began to register themselves") {
	// Backlog NY.1: kDevices is generated from every device's own `device.cmake` (ORDER, then the
	// descriptor's text). This pins the sequence of the devices that existed on 2026-10-19, so a
	// manifest edit that reshuffles them fails HERE and not in the browser's grouping. A new device
	// takes any ORDER above these; it is not added to this list, which is a pin and not an enumeration
	// (every other test walks kDevices itself).
	static constexpr const char* kPinned[] = {
		"flt1", "HARM", "OWLTT", "SKLITTER", "wayp", "drwn", "SHPR", "AMOD", "DHDS", "MSEG", "TRAK",
		"NEXP", "busu", "cmps", "LFO", "DELAY", "PITCH", "ERODER", "FVERB", "comp", "clip", "tshp", "RESONATE",
		"MACROS", "MATH", "smth", "eq", "DISPERSE", "PHFL", "STEREO", "spectral", "noise", "rtrig",
		"SNH", "STEPSEQ", "FOLLOWER", "RACK",
	};
	REQUIRE(kDeviceCount >= std::size(kPinned));
	for (size_t i = 0; i < std::size(kPinned); ++i) {
		INFO("position " << i);
		CHECK(device::sameTag(kDevices[i].traits.tag, kPinned[i]));
	}
}

TEST_CASE("third-party hosting starts as this build's default - on in a diagnostic build and off otherwise - and what a user has written wins") {
	CHECK(hosting::hostingDefault() == (FEATHERS_EXPECT_HOSTING_DEFAULT != 0));
	CHECK(hosting::hostingEnabled() == (FEATHERS_EXPECT_HOSTING_DEFAULT != 0));
	// A PREFERENCE THE USER HAS WRITTEN WINS OVER THE DEFAULT, in both directions (the editors read it with the default as the fallback).
	for (const bool written : { false, true }) {
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("feathers-hostpref-" + std::to_string(::getpid()) + (written ? "t" : "f"));
		std::filesystem::create_directories(dir);
		const char* before = std::getenv("XDG_CONFIG_HOME");
		const std::string saved = before != nullptr ? before : "";
		::setenv("XDG_CONFIG_HOME", dir.string().c_str(), 1);
		{
			EditorPrefs prefs;
			prefs.load();
			CHECK(prefs.flag(hosting::kHostPluginsKey, hosting::hostingDefault()) == hosting::hostingDefault()); // nothing written: the default
			prefs.setFlag(hosting::kHostPluginsKey, written);
		}
		EditorPrefs fresh;
		fresh.load();
		CHECK(fresh.flag(hosting::kHostPluginsKey, hosting::hostingDefault()) == written);
		if (before != nullptr) {
			::setenv("XDG_CONFIG_HOME", saved.c_str(), 1);
		}
		else {
			::unsetenv("XDG_CONFIG_HOME");
		}
		std::error_code ec;
		std::filesystem::remove_all(dir, ec);
	}
}

namespace {

/// A SCANNER THAT READS NO FILE: it answers with the plugins a test says a file holds, so the offer can be asked about without a plugin on disk.
class CannedScanner final : public hosting::FileScanner {
public:
	std::vector<hosting::PluginInfo> plugins;
	bool scan(const std::string& path, std::vector<hosting::PluginInfo>* out, std::string*) override {
		for (hosting::PluginInfo p : plugins) {
			p.path = path;
			out->push_back(std::move(p));
		}
		return true;
	}
};

hosting::PluginInfo effectNamed(const char* id, const char* name, const char* vendor) {
	hosting::PluginInfo p;
	p.id = id;
	p.name = name;
	p.vendor = vendor;
	p.features = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT };
	return p;
}

/// A DIRECTORY OF ITS OWN: a scratch search path holding one file the canned scanner "reads", and a cache that is the test's, never the user's.
struct ScratchDirectory {
	std::filesystem::path root = std::filesystem::temp_directory_path() / ("feathers-offer-" + std::to_string(reinterpret_cast<uintptr_t>(this)) + "-" + std::to_string(std::random_device {}()));
	std::unique_ptr<hosting::PluginDirectory> directory;
	CannedScanner* scanner = nullptr;
	ScratchDirectory() {
		std::filesystem::create_directories(root / "search");
		std::ofstream(root / "search" / "pack.clap") << "not a plugin";
		hosting::DirectoryPaths paths;
		paths.searchPaths = { root / "search" };
		paths.cacheFile = root / "cache" / "plugin-scan.cache";
		paths.sentinelFile = root / "cache" / "plugin-scan.sentinel";
		paths.blocklistFile = root / "config" / "plugin-blocklist.txt";
		auto canned = std::make_unique<CannedScanner>();
		scanner = canned.get();
		directory = std::make_unique<hosting::PluginDirectory>(paths, std::move(canned));
		directory->load();
	}
	~ScratchDirectory() {
		hosting::setPluginDirectoryForTest(nullptr);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
	}
};

} // namespace

TEST_CASE("the hosted Plugin is registered in every build, never a row of its own, and its scanned plugins are offered only where a scan found them and hosting is on") {
	// REGISTERED: a tag lookup and the registry walk both find it, once. (It was registered by diagnostic builds only until the scan existed.)
	size_t found = 0;
	for (const device::Descriptor& d : kDevices) {
		if (std::strcmp(d.traits.tag, "plugin") == 0) {
			++found;
			// THE GENERIC DESCRIPTOR IS NOT A ROW OF ANY MENU: a "Plugin" that names no plugin does nothing.
			CHECK(device::unlistedInAddMenus(d));
		}
	}
	CHECK(found == 1);
	CHECK(deviceForTag("plugin") != nullptr);
	for (const rack::BrowserGroup& g : rack::browseDevices(kDevices)) {
		for (const rack::BrowserEntry& e : g.entries) {
			CHECK(std::strcmp(e.deviceTag, "plugin") != 0);
		}
	}

	// A SCAN THAT FOUND NOTHING OFFERS NOTHING (the honesty rule): no rows, nothing blocked, so no submenu either.
	hosting::setHostingEnabled(true);
	ScratchDirectory scratch;
	hosting::setPluginDirectoryForTest(scratch.directory.get());
	scratch.directory->scan();
	CHECK(ui::currentPluginOffer().empty());

	// A SCAN THAT FOUND AN EFFECT AND AN INSTRUMENT: the effect is offered, by name and vendor; the instrument is hostable, and is offered only where the site has a note road
	// (this menu's site has none: the default), so it is left out here.
	scratch.scanner->plugins = { effectNamed("test.fx.one", "Echo One", "Maker"), effectNamed("test.fx.two", "Verb Two", "Other") };
	hosting::PluginInfo synth;
	synth.id = "test.synth";
	synth.name = "A Synth";
	synth.features = { CLAP_PLUGIN_FEATURE_INSTRUMENT };
	scratch.scanner->plugins.push_back(synth);
	scratch.directory->scan(true);
	const ui::PluginOffer offer = ui::currentPluginOffer();
	REQUIRE(offer.plugins.size() == 2);
	CHECK(offer.plugins[0].name == "Echo One");
	CHECK(offer.plugins[1].name == "Verb Two");
	CHECK(ui::pluginRowLabel(offer.plugins[0]) == "Echo One (Maker)");
	size_t unsupported = 0;
	for (const hosting::PluginInfo& p : scratch.directory->everything()) {
		unsupported += p.supported ? 0 : 1;
		if (p.id == "test.synth") {
			CHECK(p.supported);
			CHECK(p.needsNotes());
		}
	}
	CHECK(unsupported == 0);
	// A SITE WITH A NOTE ROAD (the Rack's chain) is offered the instrument too, after the effects by name.
	const ui::PluginOffer withNotes = ui::currentPluginOffer(true);
	REQUIRE(withNotes.plugins.size() == 3);
	CHECK(withNotes.plugins[0].name == "A Synth");

	// THE MENU: a "Plugins" submenu after the categories, each row a pick that means "add this plugin", then the rescan row.
	const std::vector<const device::Descriptor*> offered = rack::offeredDevices(kDevices);
	visage::PopupMenu menu;
	ui::addCategorisedDevices(menu, offered, [](size_t) { return true; }, &offer);
	const ui::PluginPick first = ui::pluginPickOfId(offered.size(), static_cast<int>(ui::pluginRowBase(offered.size())), offer);
	REQUIRE(first.kind == ui::PluginPick::Kind::Add);
	CHECK(first.plugin->id == "test.fx.one");
	const ui::PluginPick second = ui::pluginPickOfId(offered.size(), static_cast<int>(ui::pluginRowBase(offered.size()) + 1), offer);
	REQUIRE(second.kind == ui::PluginPick::Kind::Add);
	CHECK(second.plugin->id == "test.fx.two");
	CHECK(ui::pluginPickOfId(offered.size(), static_cast<int>(ui::pluginRowBase(offered.size()) + 2), offer).kind == ui::PluginPick::Kind::Rescan);
	// ADDING IT MAKES A DEVICE THAT IS BOUND TO THAT ID: the body the pick stores names the plugin's format and id, and the file only as a hint.
	const std::vector<uint8_t> body = ui::pluginBodyFor(*first.plugin);
	fx::plugin::Body parsed;
	REQUIRE(fx::plugin::parseBody(body.data(), body.size(), &parsed));
	CHECK(parsed.format == fx::plugin::kFormatClap);
	CHECK(parsed.id == "test.fx.one");
	CHECK(parsed.path == first.plugin->path);

	// THE PREFERENCE OFF: nothing is offered, whatever the scan holds.
	hosting::setHostingEnabled(false);
	CHECK(ui::currentPluginOffer().empty());
	hosting::setHostingEnabled(true);
	CHECK_FALSE(ui::currentPluginOffer().empty());
	hosting::setHostingEnabled(hosting::hostingDefault()); // as the build starts
}

TEST_CASE("the Linear phase extra belongs to the EQ alone: a Choice labelled Linear that is not a phase (the Drum's wire contour) does not claim it") {
	const device::Descriptor* drum = nullptr;
	const device::Descriptor* eq = nullptr;
	for (const device::Descriptor& d : kDevices) {
		if (std::strcmp(d.traits.tag, fx::drumdevice::kTraits.tag) == 0) {
			drum = &d;
		}
		if (std::strcmp(d.traits.tag, fx::eq::kTraits.tag) == 0) {
			eq = &d;
		}
	}
	REQUIRE(drum != nullptr);
	REQUIRE(eq != nullptr);
	// THE PREMISE: the Drum does carry a Choice with a label "Linear" (what the old test took for a phase), the EQ a Minimum/Linear pair.
	bool drumHasLinearLabel = false;
	for (const auto& p : drum->params) {
		for (const char* label : p.names) {
			drumHasLinearLabel = drumHasLinearLabel || std::strcmp(label, "Linear") == 0;
		}
	}
	CHECK(drumHasLinearLabel);
	CHECK_FALSE(declaresLinearPhase(*drum));
	CHECK(declaresLinearPhase(*eq));
	// AND NO OTHER DEVICE OF THE BUILD CLAIMS IT.
	for (const device::Descriptor& d : kDevices) {
		CAPTURE(d.traits.name);
		CHECK(declaresLinearPhase(d) == (&d == eq));
	}
}

namespace {
const visage::PopupMenu* optionNamed(const visage::PopupMenu& menu, const std::string& name) {
	for (const visage::PopupMenu& o : menu.options()) {
		if (o.name().toUtf8() == name) {
			return &o;
		}
	}
	return nullptr;
}
std::vector<std::string> namesOf(const visage::PopupMenu& menu) {
	std::vector<std::string> out;
	for (const visage::PopupMenu& o : menu.options()) {
		if (!o.isBreak()) {
			out.emplace_back(o.name().toUtf8());
		}
	}
	return out;
}
} // namespace

TEST_CASE("the add menu's Third Party section groups scanned plugins by creator: vendors in order without regard to case - plugins by name within - unknown vendors last") {
	// A SCAN OF THREE CREATORS: one written in lower case, one with spaces round it, and one with no vendor at all.
	hosting::PluginInfo a = effectNamed("t.a2", "zulu", "alpha");
	hosting::PluginInfo b = effectNamed("t.a1", "Echo", "alpha");
	hosting::PluginInfo c = effectNamed("t.b1", "Verb", "  Beta Labs ");
	hosting::PluginInfo d = effectNamed("t.u1", "Mystery", "");
	ui::PluginOffer offer;
	offer.plugins = { a, b, c, d };
	const std::vector<const device::Descriptor*> offered = rack::offeredDevices(kDevices);
	visage::PopupMenu menu;
	ui::addCategorisedDevices(menu, offered, [](size_t) { return true; }, &offer);

	// THE SECTION IS LAST, AFTER OUR OWN CATEGORIES, and is titled so.
	REQUIRE(menu.size() >= 2);
	CHECK(menu.options().back().name().toUtf8() == "Third Party");
	const visage::PopupMenu* section = optionNamed(menu, "Third Party");
	REQUIRE(section != nullptr);
	// ONE SUBMENU PER VENDOR, in order: alpha, Beta Labs (trimmed), Unknown. Then the foot.
	const std::vector<std::string> top = namesOf(*section);
	REQUIRE(top.size() == 4);
	CHECK(top[0] == "alpha");
	CHECK(top[1] == "Beta Labs");
	CHECK(top[2] == "Unknown");
	CHECK(top[3] == "Rescan plugins");
	// PLUGINS BY NAME WITHIN A VENDOR, without regard to case: Echo before zulu.
	const visage::PopupMenu* alpha = optionNamed(*section, "alpha");
	REQUIRE(alpha != nullptr);
	CHECK(namesOf(*alpha) == std::vector<std::string> { "Echo", "zulu" });
	// AND EVERY ROW CARRIES THE ID THAT PICKS IT: the plugin's index in the offer.
	const int base = static_cast<int>(ui::pluginRowBase(offered.size()));
	CHECK(alpha->options()[0].id() == base + 1); // Echo is plugins[1]
	CHECK(alpha->options()[1].id() == base + 0); // zulu is plugins[0]
	CHECK(ui::pluginPickOfId(offered.size(), alpha->options()[0].id(), offer).plugin->id == "t.a1");
	CHECK(ui::pluginPickOfId(offered.size(), section->options().back().id(), offer).kind == ui::PluginPick::Kind::Rescan);

	// A SINGLE CREATOR WITH FEW PLUGINS IS A FLAT LIST (no submenu): up to `kThirdPartyFlatMax`.
	ui::PluginOffer one;
	one.plugins = { a, b };
	const visage::PopupMenu flat = ui::thirdPartySection(offered.size(), one);
	const std::vector<std::string> flatNames = namesOf(flat);
	REQUIRE(flatNames.size() == 3);
	CHECK(flatNames[0] == "Echo (alpha)");
	CHECK(flatNames[1] == "zulu (alpha)");
	CHECK(flatNames[2] == "Rescan plugins");
	// ONE CREATOR WITH MORE THAN THE THRESHOLD IS GROUPED.
	ui::PluginOffer many;
	for (size_t i = 0; i <= ui::kThirdPartyFlatMax; ++i) {
		many.plugins.push_back(effectNamed(("t.m" + std::to_string(i)).c_str(), ("P" + std::to_string(i)).c_str(), "alpha"));
	}
	CHECK_FALSE(ui::thirdPartyIsFlat(many.plugins));
	CHECK(ui::thirdPartyIsFlat(one.plugins));

	// NOTHING IS OFFERED WHEN THE SCAN FOUND NOTHING (the honesty rule): no section at all.
	visage::PopupMenu bare;
	const ui::PluginOffer none;
	ui::addCategorisedDevices(bare, offered, [](size_t) { return true; }, &none);
	CHECK(optionNamed(bare, "Third Party") == nullptr);
}

TEST_CASE("two offered rows of one name and vendor that are different kinds of file are told apart by the file's extension, and a row whose name is its own is not tagged") {
	const auto row = [](const char* id, const char* name, const char* vendor, const char* format) {
		hosting::PluginInfo p = effectNamed(id, name, vendor);
		p.format = format;
		return p;
	};
	ui::PluginOffer offer;
	offer.plugins = { row("t.clap.reverb", "Big Reverb", "Maker", "clap"), row("0123456789ABCDEF0123456789ABCDEF", "big reverb ", "maker", "vst3"), row("t.clap.delay", "Delay", "Maker", "clap"),
	                  row("t.clap.same", "Big Reverb", "Other", "clap") };
	// THE PAIR (same name without regard to case or edge spaces, same vendor without regard to case): each carries its own kind
	CHECK(ui::pluginKindTag(offer.plugins, 0) == ".clap");
	CHECK(ui::pluginKindTag(offer.plugins, 1) == ".vst3");
	// A UNIQUE NAME HAS NO TAG, and a name shared with another VENDOR's plugin is not a clash (they sit in different submenus)
	CHECK(ui::pluginKindTag(offer.plugins, 2).empty());
	CHECK(ui::pluginKindTag(offer.plugins, 3).empty());
	// TWO PLUGINS OF ONE KIND OF FILE WITH ONE NAME are not told apart by the kind (it would say the same of both)
	const std::vector<hosting::PluginInfo> twins = { row("t.clap.twin1", "Twin", "Maker", "clap"), row("t.clap.twin2", "Twin", "Maker", "clap") };
	CHECK(ui::pluginKindTag(twins, 0).empty());
	CHECK(ui::pluginKindTag(twins, 1).empty());
	CHECK(ui::pluginRowName(offer.plugins, 0) == "Big Reverb (.clap)");
	CHECK(ui::pluginRowName(offer.plugins, 2) == "Delay");
	CHECK(ui::pluginRowLabelIn(offer.plugins, 1) == "big reverb  (maker, .vst3)");
	CHECK(ui::pluginRowLabelIn(offer.plugins, 2) == "Delay (Maker)"); // what it was
	// THE SUBMENU SHOWS IT: both Maker rows carry their kind, Delay does not
	ui::PluginOffer shown;
	shown.plugins = offer.plugins;
	const visage::PopupMenu section = ui::thirdPartySection(0, shown);
	const visage::PopupMenu* maker = optionNamed(section, "Maker");
	REQUIRE(maker != nullptr);
	const std::vector<std::string> names = namesOf(*maker);
	REQUIRE(names.size() == 3);
	CHECK(names[0] == "Big Reverb (.clap)"); // the menu's own order: by name without regard to case, the shorter first
	CHECK(names[1] == "big reverb  (.vst3)");
	CHECK(names[2] == "Delay");
	// and a flat list (one vendor, few rows) carries the kind beside the vendor
	ui::PluginOffer flatOffer;
	flatOffer.plugins = { offer.plugins[0], offer.plugins[1] };
	const visage::PopupMenu flat = ui::thirdPartySection(0, flatOffer);
	const std::vector<std::string> flatNames = namesOf(flat);
	REQUIRE(flatNames.size() >= 2);
	CHECK(flatNames[0] == "Big Reverb (Maker, .clap)");
	CHECK(flatNames[1] == "big reverb  (maker, .vst3)");
}
