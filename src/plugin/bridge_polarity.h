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

#pragma once

#include "backplane/sources.h"
#include "plugin/gui_bridge.h"

// WHETHER A SOURCE IS BIPOLAR, AS FEATHERS' BRIDGE KNOWS IT: declared, and as published now. Free of any UI so the bridge itself can
// ask (the routes' reach it answers a device's host services with), and the device host forwards to the same two functions.

namespace feathers {

/// **IS THE FOCUSED SOURCE BIPOLAR — AS DECLARED?** The one place that answers it for Feathers, so the
/// seatings that fill a `ModDisplay` cannot disagree.
///
/// **AN EMPTY CORE SPAN, WHICH `sources.h` EXPLICITLY BLESSES**: Feathers publishes no `SourceDesc` for
/// its core sources because they are macros and per-sound weights and every one is unipolar 0..1. So a
/// core source answers false — correct — and a device source is its device's own declaration. **IF A
/// CORE SOURCE EVER BECOMES BIPOLAR THIS GOES QUIETLY WRONG**; the fix then is to publish core descs.
inline bool sourceIsBipolar(const ParamBridge& bridge, backplane::Source source) noexcept {
	// **THE CORE SPAN IS NO LONGER EMPTY (backlog EG):** a macro switched bipolar declares itself so
	// through `ParamBridge::coreSourceDescs`, which is exactly the fix the note above named.
	return backplane::SourceView(bridge.coreSourceDescs(), bridge.devices()).isBipolar(source);
}

/// **AND WHAT IT IS PUBLISHING RIGHT NOW, which is the question a RING asks.**
///
/// `sourceIsBipolar` answers the DECLARATION — the widest signal an output can publish — and routing is
/// sized by that on purpose. A ring is drawn from this one instead: a DAHDSR whose `Env Bipolar` switch
/// is off publishes 0..1, so a route from it reaches one way, and an arc drawn symmetric would be claiming
/// a reach the route does not have.
///
/// **THE SWITCH IS NAMED BY THE DEVICE, NOT KNOWN BY THIS FUNCTION** — `SourceDesc::bipolarControl`. A
/// version that tested the device's tag for "DHDS" would be the compile-time slot branch this whole
/// registry exists to have retired.
///
/// FALSE FOR A SOURCE THAT DOES NOT EXIST: the unipolar rest is at the bottom, and drawing a one-sided
/// reach for something we cannot read beats drawing a symmetric one we cannot justify.
inline bool sourceIsBipolarNow(const ParamBridge& bridge, backplane::Source source) noexcept {
	// A MACRO'S POLARITY IS ITS MODE, NOT A CONTROL ON A DEVICE (backlog EG): its desc's flag IS the
	// live answer, and `bipolarControl` stays fixed on it, so the branch below returns it as declared.
	const device::SourceDesc* desc = backplane::SourceView(bridge.coreSourceDescs(), bridge.devices()).descOf(source);
	if (desc == nullptr || !desc->bipolar) {
		// NOT DECLARED BIPOLAR MEANS IT CANNOT BECOME SO — a switch may narrow an output, never widen
		// it past what routing was sized for.
		return false;
	}
	if (desc->bipolarControl == device::kPolarityFixed) {
		// NOTHING MOVES IT: declared bipolar and permanently so — the tracker's Pitch.
		return true;
	}
	// THE DEVICE'S OWN SWITCH, READ IN WHICHEVER CHAIN HOLDS IT — a modulator lives in the strip today,
	// but nothing in the addressing says a source must, so both are asked; each answers out of range for
	// a device that is not its own.
	const auto control = static_cast<size_t>(desc->bipolarControl);
	// A SWITCH READS ≥ 0.5; A CHOICE READS ITS ONE BIPOLAR ENTRY (`SourceDesc::bipolarChoice`).
	const auto bipolarAt = [&](float v) {
		return desc->bipolarChoice >= 0 ? std::lround(v) == desc->bipolarChoice : v >= 0.5f;
	};
	if (const size_t rackSlot = bridge.rackSlotOf(source.device); rackSlot != kNoPosition) {
		return bipolarAt(bridge.rackFieldAt(rackSlot, control));
	}
	if (const size_t fxSlot = bridge.fxSlotOf(source.device); fxSlot != kNoPosition) {
		return bipolarAt(bridge.fxFieldAt(fxSlot, control));
	}
	return false;
}

} // namespace feathers
