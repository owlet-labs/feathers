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


// PIECE 21 of the devices suite: the chorus's card, window and plot.

#include "devices/devices_common.h"

#include "plugin/ui/chorus_card.h"
#include "plugin/ui/chorus_expanded.h"

namespace {

namespace chr = feathers::fx::chorus;

/// THE DEVICE'S PUBLISHED READINGS: the sweep's base phase, the output's correlation, whether anything sounded.
std::array<float, chr::kReadingCount> chorusReadings(float phase, float correlation, bool heard) {
	std::array<float, chr::kReadingCount> v {};
	v[static_cast<size_t>(chr::Reading::BasePhase)] = phase;
	v[static_cast<size_t>(chr::Reading::Correlation)] = correlation;
	v[static_cast<size_t>(chr::Reading::Heard)] = heard ? 1.0f : 0.0f;
	return v;
}

bool contains(const std::vector<chr::Param>& list, chr::Param p) {
	return std::find(list.begin(), list.end(), p) != list.end();
}

} // namespace

TEST_CASE("CHORUS: the window offers every control the card offers, and the controls the card leaves out") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	ui::WidgetRegistry registry;
	auto view = ui::makeExpandedView(d.f.deviceHost, &d.f.bridge, registry, d.device, chr::kDescriptor);
	auto* panel = dynamic_cast<ui::ChorusExpanded*>(view.get());
	REQUIRE(panel != nullptr);
	const std::vector<chr::Param> card = d.card->addressedParamsForTest();
	const std::vector<chr::Param> window = panel->addressedParamsForTest();
	for (const chr::Param p : card) {
		if (p != chr::Param::Enabled) {
			CHECK_MESSAGE(contains(window, p), "the window lacks card control ", static_cast<int>(p));
		}
	}
	// THE WINDOW'S OWN: Shape and Seed, the ears' Offset, Feedback, and the wet's HP and LP.
	for (const chr::Param p : { chr::Param::Shape, chr::Param::Seed, chr::Param::Offset, chr::Param::Feedback, chr::Param::Hp, chr::Param::Lp }) {
		CHECK(contains(window, p));
		CHECK_FALSE(contains(card, p));
	}
	// EVERY CONTROL THE DESCRIPTOR DECLARES IS REACHABLE from the two surfaces together (the head's chip holds Enabled).
	for (size_t i = 0; i < chr::kParamCount; ++i) {
		const bool reachable = contains(window, static_cast<chr::Param>(i)) || static_cast<chr::Param>(i) == chr::Param::Enabled;
		CHECK_MESSAGE(reachable, "unreachable control ", i);
	}
}

TEST_CASE("CHORUS: a control the mode or the sync does not read is drawn disabled, and enabled again when it is read") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	ui::WidgetRegistry registry;
	auto view = ui::makeExpandedView(d.f.deviceHost, &d.f.bridge, registry, d.device, chr::kDescriptor);
	auto* panel = dynamic_cast<ui::ChorusExpanded*>(view.get());
	REQUIRE(panel != nullptr);
	panel->setBounds(0.0f, 0.0f, panel->minimumSize().x, panel->minimumSize().y);
	(void)d.card->updateContent();
	(void)panel->updateContent();
	const auto knob = [&](chr::Param p) { return dynamic_cast<ui::Knob*>(panel->face().widgetFor(p)); };
	// THE DEFAULTS: Chorus mode, Free sync, Sine.
	CHECK_FALSE(panel->face().voicesControl().enabled());
	CHECK(knob(chr::Param::Rate)->enabled());
	CHECK(knob(chr::Param::Width)->enabled());
	CHECK(knob(chr::Param::Offset)->enabled());
	CHECK(panel->face().monoSafePill().active());
	CHECK_FALSE(dynamic_cast<ui::ValueBox*>(panel->face().widgetFor(chr::Param::Seed))->enabled());
	// ENSEMBLE reads Voices.
	d.set(static_cast<size_t>(chr::Param::Mode), 1.0f);
	CHECK(d.card->updateContent());
	CHECK(panel->updateContent());
	CHECK(panel->face().voicesControl().enabled());
	CHECK(d.card->face().voicesControl().enabled());
	// WIDE reads neither Width, Offset nor Mono safe (its wet is one signal, summing to nothing in mono).
	d.set(static_cast<size_t>(chr::Param::Mode), 2.0f);
	CHECK(panel->updateContent());
	CHECK_FALSE(panel->face().voicesControl().enabled());
	CHECK_FALSE(knob(chr::Param::Width)->enabled());
	CHECK_FALSE(knob(chr::Param::Offset)->enabled());
	CHECK_FALSE(panel->face().monoSafePill().active());
	// A TEMPO DIVISION replaces Rate; DRIFT reads the Seed.
	d.set(static_cast<size_t>(chr::Param::Mode), 0.0f);
	d.set(static_cast<size_t>(chr::Param::Sync), 4.0f);
	d.set(static_cast<size_t>(chr::Param::Shape), 2.0f);
	CHECK(panel->updateContent());
	CHECK_FALSE(knob(chr::Param::Rate)->enabled());
	CHECK(dynamic_cast<ui::ValueBox*>(panel->face().widgetFor(chr::Param::Seed))->enabled());
	CHECK(knob(chr::Param::Width)->enabled());
}

TEST_CASE("CHORUS: the plot draws the engine's tap delays, and a mono fold that is flat where the device's wet sums to nothing") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	d.set(static_cast<size_t>(chr::Param::Depth), 0.8f);
	d.set(static_cast<size_t>(chr::Param::Delay), -6.0f);
	d.publish(chorusReadings(0.3f, 0.5f, true));
	REQUIRE(d.card->updateContent());
	ui::ChorusPlot& plot = d.card->face().plot();
	const double sr = d.f.deviceHost.sampleRate() > 0.0 ? d.f.deviceHost.sampleRate() : 48000.0;
	const double delayMs = std::exp2(-6.0) * 1000.0;
	const double base = std::floor(plot.drawnPhaseForTest());
	CHECK(plot.drawnPhaseForTest() == doctest::Approx(0.3).epsilon(1.0e-6));
	for (const int ear : { 0, 1 }) {
		for (const int tap : { 0, 1 }) {
			for (const size_t i : { size_t { 0 }, size_t { 17 }, size_t { 60 }, plot.trajectoryPoints() - 1 }) {
				const double u = 2.0 * static_cast<double>(i) / static_cast<double>(plot.trajectoryPoints() - 1);
				const double ph = base + u + 0.5 * tap + (ear == 0 ? -0.5 : 0.5) * 90.0 / 360.0;
				// RESTATED: Delay x (1 + Depth/2 x sine), held to what a read can take (6 samples to 8180).
				const double want = std::clamp(delayMs * (1.0 + 0.5 * 0.8 * std::sin(6.283185307179586 * ph)), 6.0 / sr * 1000.0, 8180.0 / sr * 1000.0);
				CHECK(plot.trajectoryMsForTest(ear, tap, i) == doctest::Approx(want).epsilon(2.0e-4));
			}
		}
	}
	// NOT VACUOUS: the sweep spans a real range, and the fold has a real dip at the default mix.
	double lo = 1.0e9;
	double hi = 0.0;
	for (size_t i = 0; i < plot.trajectoryPoints(); ++i) {
		lo = std::min(lo, plot.trajectoryMsForTest(0, 0, i));
		hi = std::max(hi, plot.trajectoryMsForTest(0, 0, i));
	}
	CHECK(hi - lo > 3.0);
	double deepest = 0.0;
	for (size_t i = 0; i < plot.foldPoints(); ++i) {
		deepest = std::min(deepest, plot.foldDbForTest(i));
	}
	CHECK(deepest < -6.0);
	// WIDE: the wet sums to nothing, so the fold is exactly 0 dB at every plotted frequency. Mix 0 is the dry: 0 dB too.
	d.set(static_cast<size_t>(chr::Param::Mode), 2.0f);
	REQUIRE(d.card->updateContent());
	for (size_t i = 0; i < plot.foldPoints(); ++i) {
		CHECK(plot.foldDbForTest(i) == doctest::Approx(0.0).epsilon(1.0e-9).scale(1.0));
	}
	d.set(static_cast<size_t>(chr::Param::Mode), 0.0f);
	d.set(static_cast<size_t>(chr::Param::Mix), 0.0f);
	REQUIRE(d.card->updateContent());
	for (size_t i = 0; i < plot.foldPoints(); ++i) {
		CHECK(std::fabs(plot.foldDbForTest(i)) < 1.0e-9);
	}
	// AND IT DOES NOTHING AT REST: no input moved, so no recompute.
	const int before = plot.recomputesForTest();
	(void)d.card->updateContent();
	(void)d.card->updateContent();
	CHECK(plot.recomputesForTest() == before);
}

TEST_CASE("CHORUS: the circle drags Delay and the square drags Depth, relative to the press, and a press alone writes nothing") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	d.publish(chorusReadings(0.0f, 0.0f, false));
	(void)d.card->updateContent();
	ui::ChorusPlot& plot = d.card->face().plot();
	const auto stored = [&](chr::Param p) { return d.f.deviceHost.fieldAt(d.device, static_cast<size_t>(p)); };
	const float delay0 = stored(chr::Param::Delay);
	const float depth0 = stored(chr::Param::Depth);

	// A PRESS ON THE CIRCLE WRITES NOTHING.
	const float cx = plot.delayHandleX();
	const float cy = plot.delayHandleY();
	plot.onMouseDown().callback(at(cx, cy));
	CHECK(stored(chr::Param::Delay) == delay0);
	// DRAGGING UP 15 px: the new delay is the axis's own map of 15 px more, restated.
	plot.onMouseDrag().callback(at(cx, cy - 15.0f));
	const double ms0 = std::exp2(static_cast<double>(delay0)) * 1000.0;
	const double want = std::log2(plot.yToMs(plot.msToY(ms0) - 15.0f) / 1000.0);
	CHECK(static_cast<double>(stored(chr::Param::Delay)) == doctest::Approx(want).epsilon(1.0e-5));
	plot.onMouseUp().callback(at(cx, cy - 15.0f));
	CHECK(stored(chr::Param::Depth) == depth0);
	(void)d.card->updateContent();
	// THE HANDLE FOLLOWS the new delay.
	CHECK(plot.delayHandleY() == doctest::Approx(plot.msToY(std::exp2(static_cast<double>(stored(chr::Param::Delay))) * 1000.0)).epsilon(1.0e-4));

	// THE SQUARE: Depth, from the band's top edge.
	const float delay1 = stored(chr::Param::Delay);
	const float sx = plot.depthHandleX();
	const float sy = plot.depthHandleY();
	const double ms1 = std::exp2(static_cast<double>(delay1)) * 1000.0;
	const double top0 = ms1 * (1.0 + 0.5 * static_cast<double>(depth0));
	plot.onMouseDown().callback(at(sx, sy));
	CHECK(stored(chr::Param::Depth) == depth0);
	plot.onMouseDrag().callback(at(sx, sy - 8.0f));
	const double topWant = plot.yToMs(plot.msToY(top0) - 8.0f);
	CHECK(static_cast<double>(stored(chr::Param::Depth)) == doctest::Approx(std::clamp(2.0 * (topWant / ms1 - 1.0), 0.0, 1.0)).epsilon(1.0e-5));
	plot.onMouseUp().callback(at(sx, sy - 8.0f));
	CHECK(stored(chr::Param::Depth) > depth0);
	CHECK(stored(chr::Param::Delay) == delay1);
}

TEST_CASE("CHORUS: the correlation and the base phase published by the device reach the picture") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	d.publish(chorusReadings(0.25f, 0.84f, true));
	REQUIRE(d.card->updateContent());
	ui::ChorusPlot& plot = d.card->face().plot();
	CHECK(plot.drawnCorrelationForTest() == doctest::Approx(0.84f));
	CHECK(plot.drawnHeardForTest());
	CHECK(plot.cursorX() > plot.tapsTop());
	const float x1 = plot.cursorX();
	d.publish(chorusReadings(0.5f, 0.2f, true));
	REQUIRE(d.card->updateContent());
	CHECK(plot.cursorX() > x1);
	d.publish(chorusReadings(0.5f, 0.0f, false));
	REQUIRE(d.card->updateContent());
	CHECK_FALSE(plot.drawnHeardForTest());
}

TEST_CASE("CHORUS: a greyed control's tooltip says why it is greyed, and the declared one comes back when it opens") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	(void)d.card->updateContent();
	const auto tip = [&](chr::Param p) { return std::string(ui::tooltipOf(&d.card->face().control(p))); };
	const auto declared = [](chr::Param p) { return std::string(chr::kParamDescs[static_cast<size_t>(p)].tooltip); };
	// CHORUS MODE: Voices is greyed (only Ensemble has a choice of taps).
	CHECK(tip(chr::Param::Voices).find("Greyed: only Ensemble") != std::string::npos);
	CHECK(tip(chr::Param::Voices).find(declared(chr::Param::Voices)) == 0);
	CHECK(tip(chr::Param::Width) == declared(chr::Param::Width));
	d.set(static_cast<size_t>(chr::Param::Mode), 1.0f);
	(void)d.card->updateContent();
	CHECK(tip(chr::Param::Voices) == declared(chr::Param::Voices));
	// WIDE: Width, Offset and both Mono safe controls say it is one wet signal.
	d.set(static_cast<size_t>(chr::Param::Mode), 2.0f);
	(void)d.card->updateContent();
	for (const chr::Param p : { chr::Param::Width, chr::Param::Offset, chr::Param::MonoSafe, chr::Param::MonoSafeOn }) {
		CHECK_MESSAGE(tip(p).find("Greyed: Wide is one wet signal") != std::string::npos, "control ", static_cast<int>(p));
	}
	// A TEMPO DIVISION greys Rate.
	d.set(static_cast<size_t>(chr::Param::Mode), 0.0f);
	d.set(static_cast<size_t>(chr::Param::Sync), 3.0f);
	(void)d.card->updateContent();
	CHECK(tip(chr::Param::Rate).find("Greyed: a tempo division") != std::string::npos);
}

TEST_CASE("CHORUS: Retrig is a value box on the card and the window, and Off greys Rate and Sync and says why") {
	DynCardFixture<ui::ChorusCard> d(chr::kTraits.tag);
	ui::WidgetRegistry registry;
	auto view = ui::makeExpandedView(d.f.deviceHost, &d.f.bridge, registry, d.device, chr::kDescriptor);
	auto* panel = dynamic_cast<ui::ChorusExpanded*>(view.get());
	REQUIRE(panel != nullptr);
	panel->setBounds(0.0f, 0.0f, panel->minimumSize().x, panel->minimumSize().y);
	CHECK(contains(d.card->addressedParamsForTest(), chr::Param::Retrig));
	CHECK(contains(panel->addressedParamsForTest(), chr::Param::Retrig));
	CHECK(dynamic_cast<ui::ValueBox*>(d.card->widgetForTest(chr::Param::Retrig)) != nullptr);
	CHECK(dynamic_cast<ui::ValueBox*>(panel->face().widgetFor(chr::Param::Retrig)) != nullptr);
	(void)d.card->updateContent();
	(void)panel->updateContent();
	const auto knob = [&](chr::Param p) { return dynamic_cast<ui::Knob*>(panel->face().widgetFor(p)); };
	const auto tip = [&](chr::Param p) { return std::string(ui::tooltipOf(&d.card->face().control(p))); };
	// FREE, RETRIGGER AND ONCE RUN THE SWEEP: Rate and Sync are live.
	for (const float mode : { 0.0f, 1.0f, 2.0f }) {
		d.set(static_cast<size_t>(chr::Param::Retrig), mode);
		(void)d.card->updateContent();
		(void)panel->updateContent();
		CHECK(knob(chr::Param::Rate)->enabled());
		CHECK(panel->face().syncBox().enabled());
	}
	// OFF HOLDS IT STILL: neither has anything to act on, and the tooltips say so.
	d.set(static_cast<size_t>(chr::Param::Retrig), 3.0f);
	(void)d.card->updateContent();
	(void)panel->updateContent();
	CHECK_FALSE(knob(chr::Param::Rate)->enabled());
	CHECK_FALSE(panel->face().syncBox().enabled());
	CHECK_FALSE(d.card->face().syncBox().enabled());
	CHECK(tip(chr::Param::Rate).find("Greyed: Retrig is Off") != std::string::npos);
	CHECK(tip(chr::Param::Sync).find("Greyed: Retrig is Off") != std::string::npos);
	// BACK TO FREE: the declared words return.
	d.set(static_cast<size_t>(chr::Param::Retrig), 0.0f);
	(void)d.card->updateContent();
	CHECK(tip(chr::Param::Rate) == std::string(chr::kParamDescs[static_cast<size_t>(chr::Param::Rate)].tooltip));
}

//==================================================================================================//
// THE SAMPLER'S CARD: its picture's markers and its file road                                       //
//==================================================================================================//

#include "fx/sampler/sampler_types.h"
#include "plugin/ui/sampler_card.h"

#include <cstring>
#include <filesystem>
#include <fstream>

namespace {

namespace smpw = feathers::fx::sampler;

float samplerField(DynCardFixture<ui::SamplerCard>& d, smpw::Param p) { return d.f.deviceHost.fieldAt(d.device, static_cast<size_t>(p)); }

} // namespace

TEST_CASE("Sampler card: dragging a marker on the picture writes its control, by value, and the loop's markers show only while Loop is on") {
	DynCardFixture<ui::SamplerCard> d(smpw::kTraits.tag);
	ui::SampleStrip& strip = d.card->stripForTest();
	REQUIRE(strip.width() > 40);
	CHECK_FALSE(strip.loopShownForTest());
	// START, FROM ITS PLACE AT 0 TO A QUARTER: the control reads the fraction of the picture the hand stopped at.
	const float to = strip.xOf(0.25);
	strip.dragForTest(0, strip.xOf(0.0), to);
	CHECK(samplerField(d, smpw::Param::Start) == doctest::Approx(strip.fractionOf(to)).epsilon(1e-6));
	CHECK(samplerField(d, smpw::Param::Start) == doctest::Approx(0.25).epsilon(2.0 / strip.width()));
	strip.dragForTest(1, strip.xOf(1.0), strip.xOf(0.75));
	CHECK(samplerField(d, smpw::Param::End) == doctest::Approx(0.75).epsilon(2.0 / strip.width()));
	// THE LOOP'S MARKERS ARE NOT THERE TO CATCH WHILE LOOP IS OFF: a press at Loop End's place (1.0) catches nothing.
	CHECK(strip.markerAt(strip.xOf(1.0)) == -1);
	d.set(static_cast<size_t>(smpw::Param::Loop), 1.0f);
	CHECK(strip.loopShownForTest());
	CHECK(strip.markerAt(strip.xOf(1.0)) == 3);
}

TEST_CASE("Sampler card: a file loaded through the card names itself on the picture, and a refused one leaves the card as it was") {
	const std::filesystem::path root = std::filesystem::temp_directory_path() / ("feathers-card-samples-" + std::to_string(::getpid()));
	std::filesystem::remove_all(root);
	std::filesystem::create_directories(root);
	::setenv("FEATHERS_SAMPLE_ROOT", root.string().c_str(), 1);
	{
		// A MONO FLOAT WAV OF 480 FRAMES, written from the format's own layout.
		std::vector<uint8_t> b;
		const auto put = [&b](uint64_t v, int n) {
			for (int i = 0; i < n; ++i) {
				b.push_back(static_cast<uint8_t>(v >> (8 * i)));
			}
		};
		const auto tag = [&b](const char* t) { b.insert(b.end(), t, t + 4); };
		tag("RIFF");
		put(36 + 480 * 4, 4);
		tag("WAVE");
		tag("fmt ");
		put(16, 4);
		put(3, 2);
		put(1, 2);
		put(48000, 4);
		put(48000 * 4, 4);
		put(4, 2);
		put(32, 2);
		tag("data");
		put(480 * 4, 4);
		for (int i = 0; i < 480; ++i) {
			const float v = 0.5f;
			uint32_t bits = 0;
			std::memcpy(&bits, &v, 4);
			put(bits, 4);
		}
		std::ofstream out(root / "kick.wav", std::ios::binary);
		out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
		std::ofstream(root / "notes.txt") << "not audio";
	}
	{
		DynCardFixture<ui::SamplerCard> d(smpw::kTraits.tag);
		CHECK_FALSE(d.card->loadSample((root / "kick.wav").string())); // no instance on file yet: nothing to load into, and no crash
		// AN INSTANCE, FILED THE WAY THE CONVERGER FILES ONE.
		feathers::rack::RackEngine outer { feathers::rack::kRackAxes, feathers::hostCatalogue() };
		outer.prepare(48000.0, 4096);
		const size_t lane = outer.addDevice(smpw::kTraits.tag);
		REQUIRE(lane != feathers::rack::RackEngine::kNoSlot);
		void* storage = outer.slotAtLane(lane).storage.get();
		REQUIRE(storage != nullptr);
		d.f.bridge.fxBodies().attach(d.device, storage);
		REQUIRE(d.f.deviceHost.containerSurfaceOf(d.device) == storage);
		CHECK(d.card->labelForTest().empty());
		REQUIRE(d.card->loadSample((root / "kick.wav").string()));
		CHECK(d.card->labelForTest() == "kick.wav");
		CHECK_FALSE(d.card->loadSample((root / "notes.txt").string()));
		// THE REFUSAL LEAVES ITS LINE (the reason and the path handed over) until the next good load; the sample is as it was.
		CHECK(d.card->labelForTest() == std::string("Not loaded: ") + smpw::reasonText(smpw::LoadError::BadExtension) + " (" + (root / "notes.txt").string() + ")");
		CHECK(smpw::sampleFrames(storage) == 480);
		// THE WINDOW SAYS THE SAME, and the Load button is on both.
		ui::WidgetRegistry windowRegistry;
		ui::SamplerExpanded window(d.f.deviceHost, windowRegistry, d.device, nullptr);
		window.setBounds(0, 0, 640, 480);
		(void)window.updateContent();
		CHECK(window.labelForTest() == d.card->labelForTest());
		CHECK(d.card->loadButtonForTest().isVisible());
		CHECK(window.loadButtonForTest().isVisible());
		// EACH DIALOG-ROAD FAILURE leaves its line too, on the card and in the window; a cancel leaves what was there.
		for (const char* why : { "The desktop portal did not answer", "No file dialog is available: no desktop portal, zenity or kdialog",
		                         "Not a local file: content://media/external/audio/7", "The file dialog closed without an answer" }) {
			CAPTURE(why);
			ui::FileDialogResult failed;
			failed.status = ui::FileDialogResult::Status::Failed;
			failed.error = why;
			d.card->dialogAnsweredForTest(failed);
			CHECK(d.card->labelForTest() == std::string("Not loaded: ") + why);
			CHECK(window.labelForTest() == std::string("Not loaded: ") + why);
		}
		ui::FileDialogResult cancelled;
		cancelled.status = ui::FileDialogResult::Status::Cancelled;
		window.dialogAnsweredForTest(cancelled);
		CHECK(d.card->labelForTest() == "Not loaded: The file dialog closed without an answer");
		// THE NEXT GOOD LOAD, from the window's dialog road, clears it.
		ui::FileDialogResult chosen;
		chosen.status = ui::FileDialogResult::Status::Chosen;
		chosen.path = root / "kick.wav";
		window.dialogAnsweredForTest(chosen);
		CHECK(d.card->labelForTest() == "kick.wav");
		CHECK(window.labelForTest() == "kick.wav");
		d.f.bridge.fxBodies().attach(d.device, nullptr);
	}
	::unsetenv("FEATHERS_SAMPLE_ROOT");
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
}
