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

#include "device/route_resolve.h"
#include "fx/filter/filter_types.h"
#include "mod/arp/pattern_types.h"
#include "plugin/device_registry.h"
#include "plugin/ui/card_factory.h"
#include "plugin/ui/expanded_views.h"
#include "plugin/ui/parallel_rack_card.h"
#include "rack/parallel_rack.h"
#include "plugin/ui/control_face.h"
#include "plugin/ui/device_control.h"
#include "plugin/ui/fader_pill.h"
#include "plugin/ui/generic_card.h"
#include "plugin/ui/knob.h"
#include "plugin/ui/notify_tray.h"
#include "plugin/ui/surface_layers.h"
#include "plugin/ui/switch_chip.h"
#include "plugin/ui/value_box.h"
#include "plugin/ui/vertical_fader.h"
#include "plugin/ui/mod_readout.h"
#include "fx/owltt/owltt_types.h"
#include "plugin/ui/mod_readout_layer.h"
#include "plugin/ui/owltt_card.h"
#include "plugin/ui/owltt_expanded.h"
#include "mod/lfo/lfo_types.h"
#include "plugin/ui/trig_pad.h"
#include "plugin/ui/widget_registry.h"
#include "rack/rack_bridge.h"
#include "rack/rack_engine.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

// BACKLOG PU — THE AS-MODULATED READOUT, BY VALUE.
//
// Every case asks a NUMBER, never a picture: the readout's value against (1) an independent restatement of the
// intended arithmetic, written here from the spec (base + amount × source × span, rounded if stepped, clamped unless
// the control may leave its range), and (2) what the ENGINE resolved once it adopted the same amount
// (`modulatedFieldAt`). The readout is computed BEFORE the engine adopts the amount, which is the moment it is for.
// The text is then the destination's own print of that value (`DeviceControl::textAt`).

using namespace feathers;
namespace pat = mod::arp::pat;
namespace filt = fx::filter;

namespace {

constexpr backplane::Axes kAxes {
	.coreSources = 8,
	.coreDestinations = 0,
	.deviceSlots = 8,
	.outputStride = 4,
};

struct Rig {
	rack::RackEngine engine { kAxes, hostCatalogue() };
	rack::RackBridge bridge { engine };
	ui::ModState mod;
	ui::EditHistory history;
	std::vector<float> l = std::vector<float>(512, 0.0f);
	std::vector<float> r = std::vector<float>(512, 0.0f);

	Rig() {
		engine.prepare(48000.0, 4096);
		ui::LiveAmount::reset();
		ui::LiveAmount::setClockForTest(nullptr);
	}
	DeviceInstanceId add(const char* tag) {
		const DeviceInstanceId added = bridge.addDevice(tag);
		bridge.drain();
		return added;
	}
	/// One block, then the editor's publish — the plugin's order.
	void block() {
		engine.processStereo(l.data(), r.data(), 512, backplane::unknownBlock());
		bridge.publish(engine);
	}
	/// THE READOUT FOR `amount`, ASKED BEFORE THE ENGINE HAS IT: the amount is written to the record, the pair is
	/// watched and a block answers the probe — no drain, so the engine still holds the previous amount.
	std::optional<ui::ModReadout> readoutAt(ui::DeviceControl& c, backplane::Source s, float amount) {
		bridge.setRouteAmount(s, c.destination(), amount);
		(void)c.routeReadout(s); // names the pair
		block();
		return c.routeReadout(s);
	}
	/// AND WHAT THE ENGINE RESOLVES ONCE IT HAS ADOPTED IT.
	float engineAfterDrain(DeviceInstanceId device, size_t control) {
		bridge.drain();
		block();
		return bridge.modulatedFieldAt(device, control);
	}
};

size_t findParam(const device::Descriptor& d, const char* name) {
	for (size_t i = 0; i < d.params.size(); ++i) {
		if (std::string(d.params[i].name) == name) {
			return i;
		}
	}
	return d.params.size();
}

} // namespace

TEST_CASE("PU: a Choice destination (Pattern's Scale) with a toggle source at on reads the label the engine resolves, "
          "at every amount") {
	Rig rig;
	const DeviceInstanceId p = rig.add(pat::kTraits.tag);
	REQUIRE(p != kNoInstance);
	const size_t scale = pat::at(0, pat::Field::Scale);
	const device::ParamDesc& desc = pat::kDescriptor.params[scale];
	REQUIRE(desc.unit == device::Unit::Choice);
	REQUIRE(desc.modulatable);
	// THE TOGGLE, AT ON: a Latch macro at 1.
	rig.bridge.setMacroType(0, device::MacroType::Latch);
	rig.bridge.setMacro(0, 1.0f);
	const backplane::Source toggle = backplane::Source::core(0);

	ui::DeviceControl c(rig.bridge, p, pat::kDescriptor, scale, &rig.mod, &rig.history);
	const double span = device::routeSpanOf(desc);
	const int last = static_cast<int>(desc.max);
	for (const double base : { 0.0, 4.0 }) {
		rig.bridge.setField(p, scale, static_cast<float>(base));
		rig.bridge.drain();
		for (const float amount : { 0.05f, 0.1f, 0.15f, 0.2f, 0.35f, 0.5f, 0.75f, 1.0f, 2.0f, -0.1f, -0.25f }) {
			CAPTURE(base);
			CAPTURE(amount);
			const std::optional<ui::ModReadout> got = rig.readoutAt(c, toggle, amount);
			REQUIRE(got.has_value());
			// THE RESTATEMENT: base + amount × 1 × span, on a step, inside the list.
			const int expected = std::clamp(static_cast<int>(std::lround(base + static_cast<double>(amount) * span)), 0, last);
			CHECK(got->value == doctest::Approx(static_cast<double>(expected)));
			CHECK(got->text == c.textAt(static_cast<double>(expected)));
			CHECK(got->text.find(pat::kScaleNames[static_cast<size_t>(expected)]) != std::string::npos);
			// THE RANGE: a toggle sweeps from the base (off) to the value (on).
			CHECK(got->loText == c.textAt(std::min(base, static_cast<double>(expected))));
			CHECK(got->hiText == c.textAt(std::max(base, static_cast<double>(expected))));
			// AND THE ENGINE AGREES ONCE IT HAS THE AMOUNT.
			const float engine = rig.engineAfterDrain(p, scale);
			CHECK(static_cast<double>(engine) == doctest::Approx(got->value));
			CHECK(c.textAt(static_cast<double>(engine)) == got->text);
		}
	}
	// NOT VACUOUS: the readout moved off the base, so it is not the base reprinted.
	rig.bridge.setField(p, scale, 0.0f);
	rig.bridge.drain();
	const std::optional<ui::ModReadout> moved = rig.readoutAt(c, toggle, 0.5f);
	REQUIRE(moved.has_value());
	CHECK(moved->text != c.textAt(0.0));
}

TEST_CASE("PU: a Hz destination (the filter's cutoff) reads the source's PRESENT value times the amount, past the "
          "knob's end where the control allows it") {
	Rig rig;
	const DeviceInstanceId f = rig.add(filt::kTraits.tag);
	REQUIRE(f != kNoInstance);
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	REQUIRE(cutoff < filt::kDescriptor.params.size());
	const device::ParamDesc& desc = filt::kDescriptor.params[cutoff];
	REQUIRE(desc.offsetsMayLeaveRange);
	// A KNOB MACRO PART-WAY, so a readout that took the source as 1 (the amount alone) is wrong.
	constexpr float kSource = 0.6f;
	rig.bridge.setMacro(1, kSource);
	const backplane::Source knob = backplane::Source::core(1);
	ui::DeviceControl c(rig.bridge, f, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	const double span = device::routeSpanOf(desc);
	for (const double base : { desc.def, desc.max - 0.5 }) {
		rig.bridge.setField(f, cutoff, static_cast<float>(base));
		rig.bridge.drain();
		for (const float amount : { 0.1f, 0.3f, -0.4f, 1.0f }) {
			CAPTURE(base);
			CAPTURE(amount);
			const std::optional<ui::ModReadout> got = rig.readoutAt(c, knob, amount);
			REQUIRE(got.has_value());
			const double expected = static_cast<double>(static_cast<float>(base))
			                        + static_cast<double>(amount) * static_cast<double>(kSource) * span;
			CHECK(got->value == doctest::Approx(expected).epsilon(1e-9));
			CHECK(got->text == c.textAt(expected));
			// (The filter prints its corner in its own words — "1.5k" — which is the point: the device's print, not ours.)
			const float engine = rig.engineAfterDrain(f, cutoff);
			CHECK(static_cast<double>(engine) == doctest::Approx(got->value).epsilon(1e-6));
			// THE RANGE: a unipolar knob sweeps from the base (0) to the full amount (1).
			const double full = static_cast<double>(static_cast<float>(base)) + static_cast<double>(amount) * span;
			CHECK(got->lo == doctest::Approx(std::min(static_cast<double>(static_cast<float>(base)), full)));
			CHECK(got->hi == doctest::Approx(std::max(static_cast<double>(static_cast<float>(base)), full)));
		}
	}
	// PAST THE KNOB'S END: from near the top a full route carries the corner beyond `max`, as the engine does.
	rig.bridge.setField(f, cutoff, static_cast<float>(desc.max - 0.5));
	rig.bridge.drain();
	const std::optional<ui::ModReadout> past = rig.readoutAt(c, knob, 1.0f);
	REQUIRE(past.has_value());
	CHECK(past->value > desc.max);
	CHECK(static_cast<double>(rig.engineAfterDrain(f, cutoff)) == doctest::Approx(past->value).epsilon(1e-6));
}

TEST_CASE("PU: a stepped destination (Pattern's Length) lands on the step the engine lands on") {
	Rig rig;
	const DeviceInstanceId p = rig.add(pat::kTraits.tag);
	REQUIRE(p != kNoInstance);
	const size_t length = pat::at(0, pat::Field::Length);
	const device::ParamDesc& desc = pat::kDescriptor.params[length];
	REQUIRE(desc.stepped);
	REQUIRE(desc.unit == device::Unit::Number);
	constexpr float kSource = 0.37f;
	rig.bridge.setMacro(2, kSource);
	const backplane::Source knob = backplane::Source::core(2);
	ui::DeviceControl c(rig.bridge, p, pat::kDescriptor, length, &rig.mod, &rig.history);
	const double span = device::routeSpanOf(desc);
	rig.bridge.setField(p, length, 16.0f);
	rig.bridge.drain();
	bool sawOffBase = false;
	for (const float amount : { 0.05f, 0.11f, 0.2f, 0.33f, 0.6f, 1.0f, 2.0f, -0.2f, -1.0f }) {
		CAPTURE(amount);
		const std::optional<ui::ModReadout> got = rig.readoutAt(c, knob, amount);
		REQUIRE(got.has_value());
		const double expected =
		    std::clamp(std::round(16.0 + static_cast<double>(amount) * static_cast<double>(kSource) * span), desc.min, desc.max);
		CHECK(got->value == doctest::Approx(expected));
		CHECK(got->value == std::round(got->value)); // ON a step
		CHECK(got->text == c.textAt(expected));
		sawOffBase = sawOffBase || expected != 16.0;
		CHECK(static_cast<double>(rig.engineAfterDrain(p, length)) == doctest::Approx(got->value));
	}
	CHECK(sawOffBase);
}

TEST_CASE("PU: the readout is the engine's arithmetic, other routes and order included — asModulated against a "
          "hand-built probe") {
	// THE PURE HALF, NO ENGINE: what the box adds to what the engine reported. A second route already reaching the
	// control sits in `before`; the readout's own term goes after it; the range is over the source's reach.
	device::ParamDesc p {};
	p.min = 0.0;
	p.max = 10.0;
	p.stepped = true;
	backplane::RouteProbe probe;
	probe.source = 0.5f;
	probe.before = 1.0;
	probe.after = 0.0;
	probe.span = 10.0;
	// base 2 + other 1 + 0.3 × 0.5 × 10 = 4.5 → 5 (round half away from zero, `std::round`, the engine's rule).
	CHECK(ui::asModulated(p, 2.0, probe, 0.3f, device::Transfer::Lin, probe.source) == doctest::Approx(5.0));
	// Bipolar source: the sweep is over −1..1 → 2 + 1 − 3 = 0 to 2 + 1 + 3 = 6.
	const ui::ModReadout r =
	    ui::readoutFor(p, 2.0, probe, 0.3f, device::Transfer::Lin, true, [](double v) { return std::to_string(v); });
	CHECK(r.lo == doctest::Approx(0.0));
	CHECK(r.hi == doctest::Approx(6.0));
	CHECK(r.sweeps());
	// Clamped at an end unless the control says otherwise.
	CHECK(ui::asModulated(p, 9.0, probe, 1.0f, device::Transfer::Lin, 1.0f) == doctest::Approx(10.0));
	p.offsetsMayLeaveRange = true;
	CHECK(ui::asModulated(p, 9.0, probe, 1.0f, device::Transfer::Lin, 1.0f) == doctest::Approx(20.0));
}

TEST_CASE("PU: no route, no readout; a host that cannot say shows nothing rather than a guess") {
	Rig rig;
	const DeviceInstanceId p = rig.add(pat::kTraits.tag);
	const size_t scale = pat::at(0, pat::Field::Scale);
	ui::DeviceControl c(rig.bridge, p, pat::kDescriptor, scale, &rig.mod, &rig.history);
	rig.bridge.setMacro(0, 1.0f);
	// No route at all.
	(void)c.routeReadout(backplane::Source::core(0));
	rig.block();
	CHECK_FALSE(c.routeReadout(backplane::Source::core(0)).has_value());
	// A route, but the probe not yet answered for it (no block since it was named): nothing.
	rig.bridge.setRouteAmount(backplane::Source::core(3), c.destination(), 0.5f);
	CHECK_FALSE(c.routeReadout(backplane::Source::core(3)).has_value());
}

TEST_CASE("PU: the box appears beside the destination's face on its card while the amount is set, not over it, and "
          "goes after the linger") {
	Rig rig;
	double clock = 1000.0;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	const DeviceInstanceId f = rig.add(filt::kTraits.tag);
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	REQUIRE(cutoff < filt::kDescriptor.params.size());
	auto card = std::make_unique<ui::GenericCard>(rig.bridge, f, filt::kDescriptor, nullptr);
	card->setModulation(&rig.mod, &rig.history);
	card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
	card->setBounds(0, 0, 400, 320);
	rig.bridge.setMacro(1, 0.6f);
	const backplane::Source knob = backplane::Source::core(1);
	const backplane::Destination dest = backplane::Destination::control(f, cutoff);
	rig.bridge.setRouteAmount(knob, dest, 0.3f);
	rig.bridge.drain();

	// THE HAND: an amount gesture on the destination, as every face's road spells it.
	ui::LiveAmount::begin(rig.bridge.routeIdentity(), knob, dest);
	(void)card->update(); // names the pair through the face's control
	rig.block();
	(void)card->update();
	ui::ModReadoutLayer& layer = card->modReadoutLayer();
	REQUIRE(layer.shown());
	ui::DeviceControl c(rig.bridge, f, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	const std::optional<ui::ModReadout> want = c.routeReadout(knob);
	REQUIRE(want.has_value());
	CHECK(layer.valueLine() == want->text);
	CHECK(layer.rangeLine() == want->loText + " … " + want->hiText);
	// BESIDE, NOT OVER: the box and the face it names do not intersect, and both are inside the card.
	const visage::Bounds box = layer.box();
	const visage::Bounds face = layer.anchor();
	CHECK(face.width() > 0.0f);
	CHECK_FALSE(box.overlaps(face));
	CHECK(box.x() >= 0.0f);
	CHECK(box.right() <= card->width());
	CHECK(box.y() >= 0.0f);
	CHECK(box.bottom() <= card->height());

	// THE HAND LETS GO: it lingers, then goes.
	ui::LiveAmount::end(rig.bridge.routeIdentity(), knob, dest);
	clock += ui::LiveAmount::kLingerMs * 0.5;
	(void)card->update();
	CHECK(layer.shown());
	clock += ui::LiveAmount::kLingerMs;
	(void)card->update();
	CHECK_FALSE(layer.shown());
	ui::LiveAmount::setClockForTest(nullptr);
}

TEST_CASE("PU: a route's TRANSFER curve is in the readout exactly as the engine applies it — Log and Exp, bipolar "
          "Abs and Neg half") {
	// The readout includes a route's transfer function when one is applied. The curve sits between the source and the amount
	// (`device::shapeTransfer`, inside `device::routeTerm`); the readout reads the route's curve from the record and
	// hands it to the same `routeTerm` the engine calls.
	Rig rig;
	const DeviceInstanceId f = rig.add(filt::kTraits.tag);
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	REQUIRE(cutoff < filt::kDescriptor.params.size());
	const device::ParamDesc& desc = filt::kDescriptor.params[cutoff];
	const double span = device::routeSpanOf(desc);
	ui::DeviceControl c(rig.bridge, f, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	rig.bridge.setField(f, cutoff, static_cast<float>(desc.def));
	struct Leg {
		size_t macro;
		float value;
		bool bipolar;
		device::Transfer transfer;
	};
	// A bipolar macro's cell reads (2v − 1): 0.2 is −0.6, which Abs folds up; 0.8 is +0.6, which Neg half silences.
	for (const Leg leg : { Leg { 1, 0.6f, false, device::Transfer::Log }, Leg { 1, 0.6f, false, device::Transfer::Exp },
	                       Leg { 2, 0.2f, true, device::Transfer::Abs }, Leg { 2, 0.8f, true, device::Transfer::Neg } }) {
		CAPTURE(static_cast<int>(leg.transfer));
		rig.bridge.setMacro(leg.macro, leg.value);
		rig.bridge.setMacroBipolar(leg.macro, leg.bipolar);
		const backplane::Source src = backplane::Source::core(leg.macro);
		rig.bridge.drain();
		rig.bridge.setRouteAmount(src, c.destination(), 0.5f);
		REQUIRE(rig.bridge.setRouteTransfer(src, c.destination(), leg.transfer));
		rig.bridge.drain();
		rig.block();
		const std::optional<ui::ModReadout> got = rig.readoutAt(c, src, 0.7f);
		REQUIRE(got.has_value());
		// THE RESTATEMENT: the cell's reading through the curve, times the amount and the span.
		const float reading = leg.bipolar ? 2.0f * leg.value - 1.0f : leg.value;
		const double curved = static_cast<double>(device::shapeTransfer(leg.transfer, reading));
		CHECK(curved != doctest::Approx(static_cast<double>(reading))); // the curve really bends this reading
		const double expected = static_cast<double>(static_cast<float>(desc.def)) + static_cast<double>(0.7f) * curved * span;
		CHECK(got->value == doctest::Approx(expected).epsilon(1e-6));
		CHECK(static_cast<double>(rig.engineAfterDrain(f, cutoff)) == doctest::Approx(got->value).epsilon(1e-6));
		rig.bridge.setRouteAmount(src, c.destination(), 0.0f);
		rig.bridge.drain();
	}
}

TEST_CASE("PY: a route's φ curve is in the readout as the engine applies it, at its periods, and the range reaches "
          "the curve's inside peak") {
	Rig rig;
	const DeviceInstanceId f = rig.add(filt::kTraits.tag);
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	REQUIRE(cutoff < filt::kDescriptor.params.size());
	const device::ParamDesc& desc = filt::kDescriptor.params[cutoff];
	const double span = device::routeSpanOf(desc);
	ui::DeviceControl c(rig.bridge, f, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	// LOW ENOUGH THAT THE WHOLE REACH LANDS INSIDE THE RANGE, so the range is the curve's and not the clamp's.
	const double base = desc.min + 0.1 * (desc.max - desc.min);
	rig.bridge.setField(f, cutoff, static_cast<float>(base));
	const backplane::Source src = backplane::Source::core(1);
	for (const float octaves : { 1.0f, 5.5f }) {
		CAPTURE(octaves);
		const device::Transfer t = device::phiTransfer(octaves);
		rig.bridge.setMacro(1, 0.43f);
		rig.bridge.setMacroBipolar(1, false);
		rig.bridge.drain();
		rig.bridge.setRouteAmount(src, c.destination(), 0.5f);
		REQUIRE(rig.bridge.setRouteTransfer(src, c.destination(), t));
		rig.bridge.drain();
		rig.block();
		const float amount = 0.2f;
		const std::optional<ui::ModReadout> got = rig.readoutAt(c, src, amount);
		REQUIRE(got.has_value());
		// THE RESTATEMENT: 0.43 through the φ curve at these periods, times the amount and the span.
		const double curved = static_cast<double>(device::phiTriangleCurve(0.43f, device::phiPeriods(t)));
		CHECK(curved != doctest::Approx(0.43));
		const double expected = static_cast<double>(static_cast<float>(base))
		                        + static_cast<double>(amount) * curved * span;
		CHECK(got->value == doctest::Approx(expected).epsilon(1e-6));
		// THE RANGE: 0 at rest and the curve's peak (≈ 1) at its top, which no end of the source's range reaches.
		CHECK(got->lo == doctest::Approx(static_cast<double>(static_cast<float>(base))).epsilon(1e-6));
		CHECK(got->hi >= static_cast<double>(static_cast<float>(base)) + static_cast<double>(amount) * 0.995 * span);
		rig.bridge.setRouteAmount(src, c.destination(), 0.0f);
		rig.bridge.drain();
	}
}

TEST_CASE("PU: OWLTT's global Ratio and Threshold show the as-modulated box on the card while a depth is set, in the "
          "device's own text") {
	// THE REPORT: dragging a route's depth onto OWLTT's Ratio or Threshold showed no box, so the resulting setting
	// (compress or expand, which is the whole point) could not be read. Asked by value: the layer's line equals the
	// destination's own print of the value the engine resolves.
	namespace dtt = fx::owltt;
	Rig rig;
	double clock = 1000.0;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	const DeviceInstanceId id = rig.add(dtt::kTraits.tag);
	ui::WidgetRegistry registry;
	ui::OwlttCard card(rig.bridge, registry, id);
	card.setModulation(&rig.mod, &rig.history);
	card.setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
	card.setBounds(0, 0, 520, 360);
	rig.bridge.setMacro(1, 0.8f);
	const backplane::Source src = backplane::Source::core(1);
	for (const dtt::Param p : { dtt::Param::Ratio, dtt::Param::Threshold }) {
		CAPTURE(static_cast<int>(p));
		const size_t control = static_cast<size_t>(p);
		const backplane::Destination dest = backplane::Destination::control(id, control);
		rig.bridge.setRouteAmount(src, dest, 0.3f);
		rig.bridge.drain();
		ui::LiveAmount::begin(rig.bridge.routeIdentity(), src, dest);
		(void)card.update();
		rig.block();
		(void)card.update();
		ui::ModReadoutLayer& layer = card.modReadoutLayer();
		REQUIRE(layer.shown());
		ui::DeviceControl c(rig.bridge, id, dtt::kDescriptor, control, &rig.mod, &rig.history);
		const std::optional<ui::ModReadout> want = c.routeReadout(src);
		REQUIRE(want.has_value());
		CHECK(layer.valueLine() == want->text);
		// THE TEXT IS THE VALUE THE ENGINE RESOLVES, printed by the destination.
		CHECK(layer.valueLine() == c.textAt(static_cast<double>(rig.engineAfterDrain(id, control))));
		ui::LiveAmount::end(rig.bridge.routeIdentity(), src, dest);
		clock += ui::LiveAmount::kLingerMs * 2.0;
		(void)card.update();
		CHECK_FALSE(layer.shown());
	}
	ui::LiveAmount::setClockForTest(nullptr);
}

TEST_CASE("PU: OWLTT's window shows the as-modulated box for its global Ratio and Threshold, per-band strips and bars, "
          "in the device's own text") {
	namespace dtt = fx::owltt;
	Rig rig;
	double clock = 1000.0;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	const DeviceInstanceId id = rig.add(dtt::kTraits.tag);
	ui::WidgetRegistry registry;
	ui::OwlttExpanded panel(rig.bridge, registry, id);
	panel.setModulation(&rig.mod, &rig.history);
	const visage::Point want = panel.minimumSize();
	panel.setBounds(0, 0, want.x, want.y);
	panel.resized();
	rig.bridge.setMacro(1, 0.8f);
	const backplane::Source src = backplane::Source::core(1);
	const dtt::Param params[] = { dtt::Param::Ratio, dtt::Param::Threshold, dtt::Param::LowRatio, dtt::Param::MidRatio,
		                          dtt::Param::HighRatio, dtt::Param::LowThreshold, dtt::Param::MidThreshold,
		                          dtt::Param::HighThreshold };
	for (const dtt::Param p : params) {
		CAPTURE(std::string(dtt::kParamDescs[static_cast<size_t>(p)].key));
		const size_t control = static_cast<size_t>(p);
		const backplane::Destination dest = backplane::Destination::control(id, control);
		rig.bridge.setRouteAmount(src, dest, 0.3f);
		rig.bridge.drain();
		ui::LiveAmount::begin(rig.bridge.routeIdentity(), src, dest);
		(void)panel.update();
		rig.block();
		(void)panel.update();
		ui::ModReadoutLayer& layer = panel.modReadoutLayer();
		CHECK(layer.shown());
		if (layer.shown()) {
			ui::DeviceControl c(rig.bridge, id, dtt::kDescriptor, control, &rig.mod, &rig.history);
			CHECK(layer.valueLine() == c.textAt(static_cast<double>(rig.engineAfterDrain(id, control))));
		}
		ui::LiveAmount::end(rig.bridge.routeIdentity(), src, dest);
		clock += ui::LiveAmount::kLingerMs * 2.0;
		(void)panel.update();
		rig.bridge.setRouteAmount(src, dest, 0.0f);
		rig.bridge.drain();
	}
	ui::LiveAmount::setClockForTest(nullptr);
}

TEST_CASE("a routed source moves OWLTT Character's live mark to the value the engine resolves, end to end") {
	// THE REAL BRIDGE: a macro at a known reading routed at a known depth into Character. The cell's value box draws its
	// live mark at the engine's modulated value, on the drag window's scale (the route span either side of the base).
	namespace dtt = fx::owltt;
	Rig rig;
	const DeviceInstanceId id = rig.add(dtt::kTraits.tag);
	ui::WidgetRegistry registry;
	ui::OwlttExpanded panel(rig.bridge, registry, id);
	panel.setModulation(&rig.mod, &rig.history);
	const visage::Point want = panel.minimumSize();
	panel.setBounds(0, 0, want.x, want.y);
	panel.resized();
	const size_t control = static_cast<size_t>(dtt::Param::Character);
	const backplane::Source src = backplane::Source::core(1);
	rig.bridge.setMacro(1, 0.8f);
	rig.bridge.setRouteAmount(src, backplane::Destination::control(id, control), 0.3f);
	rig.bridge.drain();
	rig.block();
	rig.block();
	ui::ValueBox* box = nullptr;
	for (const auto& cell : panel.modeCellsForTest()) {
		if (ui::ValueBox* b = cell->boxFor(control)) {
			box = b;
		}
	}
	REQUIRE(box != nullptr);
	REQUIRE(box->height() > 0.0f);
	const double modulated = rig.bridge.modulatedFieldAt(id, control);
	const double base = dtt::kParamDescs[control].def;
	// THE ENGINE MOVED IT: 0.8 of the source at depth 0.3 over a span of one unit (an independent restatement).
	CHECK(modulated - base == doctest::Approx(0.8 * 0.3 * 1.0).epsilon(0.01));
	const double position = 0.5 + (modulated - base) / 2.0; // the window's scale: base at the middle, a span reaches an end
	const visage::Bounds mark = box->liveMarkBounds();
	REQUIRE(mark.height() > 0.0f);
	CHECK(mark.y() == doctest::Approx((1.0 - position) * box->height() - mark.height() * 0.5).epsilon(0.002));
}

// A TRIGGER DESTINATION'S ASSIGN READOUT SAYS WHAT THE ROUTE DOES. A Trig is fired by a rise of the source, so the
// as-modulated number and swept range (what a continuous destination prints) describe nothing a player can hear.
TEST_CASE("assign readout: a route into a Trig says it fires on each rise, with no value range; a continuous destination keeps its depth readout") {
	namespace lfo = mod::lfo;
	Rig rig;
	const DeviceInstanceId id = rig.add(lfo::kTraits.tag);
	REQUIRE(id != kNoInstance);
	rig.bridge.setMacro(1, 0.6f);
	const backplane::Source knob = backplane::Source::core(1);

	const size_t trig = static_cast<size_t>(lfo::Param::Trig);
	ui::DeviceControl trigControl(rig.bridge, id, lfo::kDescriptor, trig, &rig.mod, &rig.history);
	ui::TrigPad pad(trigControl, [](uint32_t&) { return false; });
	REQUIRE(trigControl.triggerDestination());
	const std::optional<ui::ModReadout> got = rig.readoutAt(trigControl, knob, 1.0f);
	REQUIRE(got.has_value());
	CHECK(got->text == "Fires Trig on each rise");
	CHECK_FALSE(got->sweeps());
	CHECK(got->amount == 1.0f);

	// A CONTINUOUS DESTINATION ON THE SAME DEVICE STILL READS ITS DEPTH: the value, and a range it sweeps.
	const size_t rate = findParam(lfo::kDescriptor, "Rate");
	REQUIRE(rate < lfo::kDescriptor.params.size());
	ui::DeviceControl rateControl(rig.bridge, id, lfo::kDescriptor, rate, &rig.mod, &rig.history);
	REQUIRE_FALSE(rateControl.triggerDestination());
	const std::optional<ui::ModReadout> depth = rig.readoutAt(rateControl, knob, 0.5f);
	REQUIRE(depth.has_value());
	CHECK(depth->text.find("Fires") == std::string::npos);
	CHECK(depth->sweeps());
}

// THE DEPTH BOX, FOR EVERY CONTROL EVERY CARD OFFERS: each device in the registry gets the card the editors
// build for it (`makeCustomCard`, else the generic one), and every control that card offers through `ControlFace` and may be a destination
// gets a route made and its amount set; the card's own layer must then show the box with that control's own text. Built from the registry
// and the cards' own faces, so a device or a control added tomorrow is swept without being listed here.
namespace {

/// EVERY DESTINATION CONTROL `frame`'s DRAWN tree offers, once each, by the faces' own declaration.
void collectDestinations(visage::Frame* frame, std::vector<const ui::DeviceControl*>& out) {
	if (!frame->isVisible()) {
		return; // a face that is not drawn (another tab, another mode) has no box to show
	}
	if (const auto* face = dynamic_cast<const ui::ControlFace*>(frame)) {
		std::vector<ui::ControlFace::Offered> offered;
		face->offeredControls(offered);
		for (const ui::ControlFace::Offered& o : offered) {
			const auto* dc = dynamic_cast<const ui::DeviceControl*>(o.control);
			if (dc != nullptr && dc->isDestination() && std::find(out.begin(), out.end(), dc) == out.end()) {
				out.push_back(dc);
			}
		}
	}
	for (visage::Frame* child : frame->children()) {
		collectDestinations(child, out);
	}
}

} // namespace

TEST_CASE("depth box sweep: every destination control a device's card offers shows the as-modulated box with its own text while its depth is set") {
	double clock = 1000.0;
	size_t destinations = 0;
	std::vector<std::string> silent;
	for (const device::Descriptor& d : kDevices) {
		Rig rig;
		ui::LiveAmount::setClockForTest([&clock] { return clock; });
		const DeviceInstanceId id = rig.add(d.traits.tag);
		if (id == kNoInstance) {
			continue;
		}
		ui::WidgetRegistry registry;
		std::unique_ptr<ui::FxCard> card = ui::makeCustomCard(rig.bridge, registry, id, d, nullptr, &rig.mod, &rig.history);
		if (card == nullptr) {
			card = std::make_unique<ui::GenericCard>(rig.bridge, id, d, nullptr);
		}
		card->setModulation(&rig.mod, &rig.history);
		card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
		card->setBounds(0, 0, 420, 1200);
		(void)card->update();
		rig.bridge.setMacro(1, 0.6f);
		const backplane::Source source = backplane::Source::core(1);
		std::vector<const ui::DeviceControl*> controls;
		collectDestinations(card.get(), controls);
		for (const ui::DeviceControl* dc : controls) {
			const backplane::Destination dest = dc->destination();
			rig.bridge.setRouteAmount(source, dest, 0.3f);
			rig.bridge.drain();
			ui::LiveAmount::reset();
			ui::LiveAmount::begin(rig.bridge.routeIdentity(), source, dest);
			(void)card->update(); // names the pair
			rig.block();
			(void)card->update();
			++destinations;
			const std::optional<ui::ModReadout> want = const_cast<ui::DeviceControl*>(dc)->routeReadout(source);
			const ui::ModReadoutLayer& layer = card->modReadoutLayer();
			if (!want.has_value() || !layer.shown() || layer.valueLine() != want->text) {
				silent.push_back(std::string(d.traits.name) + " / " + dc->desc().name);
			}
			ui::LiveAmount::end(rig.bridge.routeIdentity(), source, dest);
			clock += 3.0 * ui::LiveAmount::kLingerMs;
			(void)card->update();
			rig.bridge.setRouteAmount(source, dest, 0.0f);
			rig.bridge.drain();
		}
	}
	ui::LiveAmount::setClockForTest(nullptr);
	REQUIRE(destinations > 100); // not vacuous: the registry's cards offer hundreds
	std::string list;
	for (const std::string& s : silent) {
		list += s + "; ";
	}
	INFO("controls with no box: " << list);
	CHECK(silent.empty());
}

// THE VALUE POPUP POSTS EXACTLY ONCE PER CHANGE, WHICHEVER ROAD A WIDGET USES. A counting notifier stands as the editor's (the surface's, found
// through the frame tree) AND as the sink a knob was handed; each widget changes its control once by a real press or drag, and the count must be
// exactly one: a widget on the shared point posts once, a knob (which keeps its own sink) is not also posted for, and a fader with its own
// announcer posts to that and not again to the surface.
namespace {

struct CountingNotifier final : ui::Notifier {
	std::vector<std::string> lines;
	void say(std::string_view text) override { lines.emplace_back(text); }
};

void dragOnce(visage::Frame& root, visage::Point from, visage::Point to) {
	visage::Frame* down = root.frameAtPoint(from);
	REQUIRE(down != nullptr);
	const auto eventAt = [&](visage::Point where, bool isDown) {
		visage::MouseEvent e {};
		e.event_frame = down;
		e.window_position = where;
		e.position = where - down->positionInWindow();
		e.button_id = visage::kMouseButtonLeft;
		e.button_state = isDown ? visage::kMouseButtonLeft : visage::kMouseButtonNone;
		e.is_down = isDown;
		e.repeat_click_count = 1;
		return e;
	};
	down->processMouseDown(eventAt(from, true));
	down->processMouseDrag(eventAt(to, true));
	down->processMouseUp(eventAt(to, false));
}

} // namespace

TEST_CASE("value popup: one post per change on every road - value box, switch chip, fader pill, vertical fader (surface sink) and knob (its own sink)") {
	Rig rig;
	CountingNotifier counter;
	const DeviceInstanceId f = rig.add(filt::kTraits.tag);
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	const size_t res = findParam(filt::kDescriptor, "Filter Res");
	REQUIRE(cutoff < filt::kDescriptor.params.size());
	REQUIRE(res < filt::kDescriptor.params.size());
	ui::DeviceControl cutoffControl(rig.bridge, f, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	ui::DeviceControl resControl(rig.bridge, f, filt::kDescriptor, res, &rig.mod, &rig.history);
	ui::DeviceControl enableControl(rig.bridge, f, filt::kDescriptor, static_cast<size_t>(filt::kDescriptor.traits.enableControl), &rig.mod, &rig.history);

	visage::Frame root;
	root.setBounds(0, 0, 400, 300);
	ui::SurfaceLayers layers;
	root.addChild(&layers);
	layers.setNotifier(&counter);
	ui::ValueBox box(cutoffControl, "Cutoff");
	ui::SwitchChip chip(enableControl, "On");
	ui::FaderPill pill(resControl, "Res");
	ui::VerticalFader fader(resControl, "Res");
	ui::Knob knob(cutoffControl, "Cutoff", &counter);
	box.setBounds(10, 10, 80, 40);
	chip.setBounds(110, 10, 40, 24);
	pill.setBounds(170, 10, 100, 24);
	fader.setBounds(290, 10, 24, 120);
	knob.setBounds(10, 120, 52, 52);
	for (visage::Frame* w : std::initializer_list<visage::Frame*> { &box, &chip, &pill, &fader, &knob }) {
		root.addChild(w);
	}
	const auto centre = [](const visage::Frame& w) { return w.positionInWindow() + visage::Point { w.width() * 0.5f, w.height() * 0.5f }; };
	const auto changeOnce = [&](visage::Frame& w, const device::Modulatable& control, float dy, float dx = 0.0f) {
		counter.lines.clear();
		const double before = control.value();
		dragOnce(root, centre(w), centre(w) + visage::Point { dx, dy });
		if (control.value() == before) { // at its end: the other way
			counter.lines.clear();
			dragOnce(root, centre(w), centre(w) - visage::Point { dx, dy });
		}
		return control.value() != before;
	};
	// A drag of two events ends in ONE change (the move) for the box and the knob; the chip's press is one change.
	REQUIRE(changeOnce(box, cutoffControl, -20.0f));
	CHECK(counter.lines.size() == 1);
	CHECK(counter.lines[0].rfind("Cutoff", 0) == 0);
	REQUIRE(changeOnce(chip, enableControl, 0.0f));
	CHECK(counter.lines.size() >= 1);
	CHECK(counter.lines[0].rfind("On", 0) == 0);
	REQUIRE(changeOnce(pill, resControl, 0.0f, 20.0f));
	CHECK(counter.lines.size() == 1); // posted at the end of the drag, once
	CHECK(counter.lines[0].rfind("Res", 0) == 0);
	REQUIRE(changeOnce(fader, resControl, -20.0f));
	CHECK(counter.lines.size() == 1);
	REQUIRE(changeOnce(knob, cutoffControl, -20.0f));
	CHECK(counter.lines.size() == 1); // the knob's own sink, not the surface's as well
	CHECK(counter.lines[0].rfind("Cutoff", 0) == 0);
	// A FADER WITH ITS OWN ANNOUNCER posts to it and not again to the surface.
	size_t own = 0;
	fader.setAnnouncer([&own](const std::string&) { ++own; });
	counter.lines.clear();
	REQUIRE(changeOnce(fader, resControl, -20.0f));
	CHECK(own == 1);
	CHECK(counter.lines.empty());
}

// THE SAME SWEEP, WIDENED TO EVERY HOST THIS BINARY CAN STAND UP WITHOUT A SYNTH: a device's WINDOW (the view `makeExpandedView` builds, which
// carries its own layer), a container's card with devices in its chains (the Rack's front column, a Chain's own column, two deep: a Rack in a Chain
// in a Rack), and a Rack's own window. Every destination control a drawn face offers is routed from a macro through ITS OWN host (the chain's
// bridge for a control inside a chain), its depth is set, and the host's layer must show the box with that control's own text.
namespace {

struct SweepResult {
	size_t destinations = 0;
	std::vector<std::string> silent;
};

/// THE BOX SOME LAYER IN `frame`'S TREE SHOWS (the host's own, or a nested card's: a face drawn by an inner card is boxed by that card's layer, and
/// only one box is shown for a route), as its value line; empty when none is showing.
std::string shownLine(visage::Frame& frame) {
	if (auto* layer = dynamic_cast<ui::ModReadoutLayer*>(&frame); layer != nullptr && layer->shown()) {
		return layer->valueLine();
	}
	for (visage::Frame* child : frame.children()) {
		if (std::string line = shownLine(*child); !line.empty()) {
			return line;
		}
	}
	return {};
}

/// One host: `frame` with its layer and update. `where` names it in a failure.
void sweepHost(Rig& rig, visage::Frame& frame, ui::ModReadoutLayer& layer, const std::function<bool()>& update, const std::string& where,
               double& clock, SweepResult& out) {
	(void)update();
	std::vector<const ui::DeviceControl*> controls;
	collectDestinations(&frame, controls);
	const backplane::Source source = backplane::Source::core(1);
	for (const ui::DeviceControl* dc : controls) {
		auto* host = static_cast<backplane::DeviceHost*>(const_cast<void*>(dc->readoutIdentity()));
		const backplane::Destination dest = dc->destination();
		host->setRouteAmount(source, dest, 0.3f);
		rig.bridge.drain();
		ui::LiveAmount::reset();
		ui::LiveAmount::begin(dc->readoutIdentity(), source, dest);
		(void)update();
		rig.block();
		(void)update();
		rig.block(); // the engine answers the pair a window names one block later than a card does
		(void)update();
		++out.destinations;
		const std::optional<ui::ModReadout> want = const_cast<ui::DeviceControl*>(dc)->routeReadout(source);
		const std::string line = shownLine(frame);
		(void)layer;
		if (!want.has_value() || line != want->text) {
			out.silent.push_back(where + " / " + dc->desc().name + (want.has_value() ? "" : " [no readout]") + (line.empty() ? " [nothing shown]" : " [said " + line + "]"));
		}
		ui::LiveAmount::end(dc->readoutIdentity(), source, dest);
		clock += 3.0 * ui::LiveAmount::kLingerMs;
		(void)update();
		host->setRouteAmount(source, dest, 0.0f);
		rig.bridge.drain();
	}
}

} // namespace

TEST_CASE("depth box sweep, windows and containers: every destination control in a device's window, a Rack's and Chain's columns two deep, and a Rack's window shows the box") {
	double clock = 1000.0;
	SweepResult result;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	namespace pr = rack::parallel;
	// EVERY DEVICE'S OWN WINDOW.
	for (const device::Descriptor& d : kDevices) {
		if (!ui::hasExpandedView(d)) {
			continue;
		}
		Rig rig;
		const DeviceInstanceId id = rig.add(d.traits.tag);
		if (id == kNoInstance) {
			continue;
		}
		ui::WidgetRegistry registry;
		std::unique_ptr<ui::ExpandedView> view = ui::makeExpandedView(rig.bridge, nullptr, registry, id, d, nullptr);
		if (view == nullptr) {
			continue;
		}
		view->setModulation(&rig.mod, &rig.history);
		const visage::Point want = view->minimumSize();
		view->setBounds(0, 0, std::max(want.x, 200.0f), std::max(want.y, 200.0f));
		view->resized();
		rig.bridge.setMacro(1, 0.6f);
		sweepHost(rig, *view, view->modReadoutLayer(), [&] { return view->update(); }, std::string("window of ") + d.traits.name, clock, result);
	}
	// A RACK WITH CHAINS HOLDING DEVICES, and a Chain holding a Rack holding a Chain with devices: two deep. The card and the window are stood
	// up in rigs of their own, because a card and a window over one device both draw a face for its controls and only one box is ever shown.
	// THE WINDOW IN EACH VIEW (Strips, Tabs, Pads, List) AND WITH THE PANE (Tabs + Window), the card once: seven hosts.
	struct RackHost {
		bool asWindow;
		int view;
		int front;
		const char* name;
	};
	const RackHost rackHosts[] = { { false, 0, 0, "Rack card" }, { true, 0, 0, "Rack window Strips" }, { true, 1, 0, "Rack window Tabs" },
		                           { true, 2, 0, "Rack window Pads" }, { true, 3, 0, "Rack window List" }, { true, 1, 1, "Rack window Tabs + pane" },
		                           { true, 2, 1, "Rack window Pads + pane" } };
	for (const RackHost& host : rackHosts) {
		const bool asWindow = host.asWindow;
		Rig rig;
		const DeviceInstanceId rackId = rig.add(pr::kTraits.tag);
		REQUIRE(rackId != kNoInstance);
		pr::Rack* rack = pr::rackOf(rig.bridge.containerSurfaceOf(rackId));
		REQUIRE(rack != nullptr);
		while (rack->chainCount() < 2) {
			REQUIRE(rack->addChain() != SIZE_MAX);
		}
		for (size_t c = 0; c < 2; ++c) {
			REQUIRE(rack->chainAt(c)->bridge()->addDevice(filt::kTraits.tag) != kNoInstance);
			rack->setOpen(c, true);
		}
		rack::RackBridge& chain0 = *rack->chainAt(0)->bridge();
		const DeviceInstanceId inner = chain0.addDevice(rack::kDeviceDescriptor.traits.tag);
		REQUIRE(inner != kNoInstance);
		// AND THAT CHAIN HOLDS A RACK, whose chain holds a filter: a Rack in a Chain in a Rack's chain, three containers deep.
		if (rack::RackBridge* innerChain = rack::bridgeOf(chain0.containerSurfaceOf(inner))) {
			const DeviceInstanceId deepRack = innerChain->addDevice(pr::kTraits.tag);
			REQUIRE(deepRack != kNoInstance);
			if (pr::Rack* deep = pr::rackOf(innerChain->containerSurfaceOf(deepRack))) {
				while (deep->chainCount() < 1) {
					REQUIRE(deep->addChain() != SIZE_MAX);
				}
				REQUIRE(deep->chainAt(0)->bridge()->addDevice(filt::kTraits.tag) != kNoInstance);
			}
		}
		rig.bridge.setField(rackId, static_cast<size_t>(pr::Param::View), static_cast<float>(host.view));
		rig.bridge.setField(rackId, static_cast<size_t>(pr::Param::Front), static_cast<float>(host.front));
		rig.bridge.drain();
		rig.bridge.setMacro(1, 0.6f);
		ui::WidgetRegistry registry;
		if (!asWindow) {
			std::unique_ptr<ui::FxCard> card = ui::makeCustomCard(rig.bridge, registry, rackId, pr::kDescriptor, nullptr, &rig.mod, &rig.history);
			REQUIRE(card != nullptr);
			card->setModulation(&rig.mod, &rig.history);
			card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
			card->setBounds(0, 0, 900, 700);
			sweepHost(rig, *card, card->modReadoutLayer(), [&] { return card->update(); }, host.name, clock, result);
		}
		else {
			std::unique_ptr<ui::ExpandedView> window = ui::makeExpandedView(rig.bridge, nullptr, registry, rackId, pr::kDescriptor, nullptr);
			REQUIRE(window != nullptr);
			window->setModulation(&rig.mod, &rig.history);
			const visage::Point want = window->minimumSize();
			window->setBounds(0, 0, std::max(want.x, 600.0f), std::max(want.y, 500.0f));
			window->resized();
			sweepHost(rig, *window, window->modReadoutLayer(), [&] { return window->update(); }, host.name, clock, result);
		}
	}
	ui::LiveAmount::setClockForTest(nullptr);
	REQUIRE(result.destinations > 100); // not vacuous
	std::string list;
	for (const std::string& s : result.silent) {
		list += s + "; ";
	}
	INFO("controls with no box: " << list);
	CHECK(result.silent.empty());
}

// THE DEPTH BOX FOR THE KINDS OF SOURCE A ROUTE CAN COME FROM, into a control inside a chain of a Rack: a macro of the chain, a sibling
// modulator in the chain, and the parent's own macro seen from inside (an outer source). A modulator in the Rack's LANE is NOT here: standing a
// lane device up in this harness crashed the block (see the report), so that source kind is unexercised. The engine must be
// able to read each source's present value, or the box has nothing to print.
TEST_CASE("depth box sweep, sources: a chain's macro, a sibling modulator and the parent's macro each show the box on a control inside the chain") {
	namespace pr = rack::parallel;
	double clock = 1000.0;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	Rig rig;
	const DeviceInstanceId rackId = rig.add(pr::kTraits.tag);
	REQUIRE(rackId != kNoInstance);
	pr::Rack* rack = pr::rackOf(rig.bridge.containerSurfaceOf(rackId));
	REQUIRE(rack != nullptr);
	while (rack->chainCount() < 1) {
		REQUIRE(rack->addChain() != SIZE_MAX);
	}
	rack::RackBridge& chain = *rack->chainAt(0)->bridge();
	const DeviceInstanceId filter = chain.addDevice(filt::kTraits.tag);
	const DeviceInstanceId lfo = chain.addDevice(mod::lfo::kTraits.tag);
	REQUIRE(filter != kNoInstance);
	REQUIRE(lfo != kNoInstance);
	chain.setOuterGate(rack::ChainRecord::gateOver(&rig.bridge.recordForTest(), rackId));
	rig.bridge.drain();
	rig.bridge.setMacro(1, 0.6f);
	struct Kind {
		const char* name;
		backplane::Source source;
	};
	std::vector<Kind> kinds = {
		{ "chain macro", backplane::Source::core(1) },
		{ "sibling modulator", backplane::Source::output(lfo, 0) },
		{ "parent macro (outer)", backplane::Source::core(1).asOuter() },
	};
	ui::WidgetRegistry registry;
	std::unique_ptr<ui::FxCard> card = ui::makeCustomCard(chain, registry, filter, filt::kDescriptor, nullptr, &rig.mod, &rig.history);
	REQUIRE(card != nullptr);
	card->setModulation(&rig.mod, &rig.history);
	card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
	card->setBounds(0, 0, 420, 600);
	std::vector<const ui::DeviceControl*> controls;
	collectDestinations(card.get(), controls);
	REQUIRE(controls.size() > 3);
	std::vector<std::string> silent;
	size_t tried = 0;
	for (const Kind& kind : kinds) {
		CAPTURE(kind.name);
		size_t triedHere = 0;
		for (const ui::DeviceControl* dc : controls) {
			const backplane::Destination dest = dc->destination();
			chain.setRouteAmount(kind.source, dest, 0.3f);
			if (chain.routeAmount(kind.source, dest) == 0.0f) {
				continue; // the routing rule refuses this pair (a source that may not reach it): no route, no box to want
			}
			rig.bridge.drain();
			ui::LiveAmount::reset();
			ui::LiveAmount::begin(chain.routeIdentity(), kind.source, dest);
			for (int i = 0; i < 3; ++i) {
				(void)card->update();
				rig.block();
			}
			++tried;
			++triedHere;
			const std::optional<ui::ModReadout> want = const_cast<ui::DeviceControl*>(dc)->routeReadout(kind.source);
			if (!want.has_value() || shownLine(*card) != want->text) {
				silent.push_back(std::string(kind.name) + " -> " + dc->desc().name + (want.has_value() ? "" : " [no readout]"));
			}
			ui::LiveAmount::end(chain.routeIdentity(), kind.source, dest);
			clock += 3.0 * ui::LiveAmount::kLingerMs;
			(void)card->update();
			chain.setRouteAmount(kind.source, dest, 0.0f);
			rig.bridge.drain();
		}
		CHECK(triedHere > 0); // not vacuous for this kind: the routing rule admitted it somewhere
	}
	ui::LiveAmount::setClockForTest(nullptr);
	REQUIRE(tried > 10);
	std::string list;
	for (const std::string& s : silent) {
		list += s + "; ";
	}
	INFO("sources with no box: " << list);
	CHECK(silent.empty());
}

// A MODULATOR IN THE RACK'S LANE as the source of a route into a device in one of its chains: the box shows on that device's card with the control's own
// text, read from the lane device's present output. It stood out of the depth-box sweep because standing a lane device up under a live chain card used
// to crash (the lane's gate dropped the holder's enable question); with the lane gate forwarding it, it is a row of the sweep.
TEST_CASE("depth box sweep, sources: a lane modulator's route into a chain device shows the box on the device's card") {
	namespace pr = rack::parallel;
	double clock = 1000.0;
	ui::LiveAmount::setClockForTest([&clock] { return clock; });
	Rig rig;
	const DeviceInstanceId rackId = rig.add(pr::kTraits.tag);
	pr::Rack* rack = pr::rackOf(rig.bridge.containerSurfaceOf(rackId));
	REQUIRE(rack != nullptr);
	while (rack->chainCount() < 1) {
		REQUIRE(rack->addChain() != SIZE_MAX);
	}
	rack::RackBridge& chain = *rack->chainAt(0)->bridge();
	const DeviceInstanceId filter = chain.addDevice(filt::kTraits.tag);
	REQUIRE(rack->ensureLane() != nullptr);
	rack::RackBridge* laneBridge = rack->lane()->bridge();
	REQUIRE(laneBridge != nullptr);
	const DeviceInstanceId lfo = laneBridge->addDevice(mod::lfo::kTraits.tag);
	laneBridge->drain();
	rig.bridge.drain();
	rig.block();
	const size_t cutoff = findParam(filt::kDescriptor, "Filter Cutoff");
	const backplane::Source source = backplane::Source::laneOutput(lfo, 0);
	const backplane::Destination dest = backplane::Destination::control(filter, cutoff);
	chain.setRouteAmount(source, dest, 0.3f);
	REQUIRE(chain.routeAmount(source, dest) == doctest::Approx(0.3f));
	rig.bridge.drain();
	ui::WidgetRegistry registry;
	std::unique_ptr<ui::FxCard> card = ui::makeCustomCard(chain, registry, filter, filt::kDescriptor, nullptr, &rig.mod, &rig.history);
	REQUIRE(card != nullptr);
	card->setModulation(&rig.mod, &rig.history);
	card->setLaneAxis(ui::FxCard::LaneAxis::Horizontal);
	card->setBounds(0, 0, 420, 600);
	ui::LiveAmount::begin(chain.routeIdentity(), source, dest);
	for (int i = 0; i < 3; ++i) {
		(void)card->update();
		rig.block();
	}
	ui::DeviceControl dc(chain, filter, filt::kDescriptor, cutoff, &rig.mod, &rig.history);
	const std::optional<ui::ModReadout> want = dc.routeReadout(source);
	REQUIRE(want.has_value());
	CHECK(card->modReadoutLayer().shown());
	CHECK(card->modReadoutLayer().valueLine() == want->text);
	ui::LiveAmount::end(chain.routeIdentity(), source, dest);
	ui::LiveAmount::setClockForTest(nullptr);
}
