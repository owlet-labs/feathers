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

#include "backplane/device_host.h"
#include "device/modulatable.h"

#include <algorithm>

// **HOW FAR EVERY ROUTE INTO ONE CONTROL CAN MOVE IT**, summed over the routes: what a ring that is not about one focused source
// draws (a hosted plugin's own editor, told through the param-mod-display extension). Each route adds amount x its curve's
// extremes over what its source can say now, which is exactly the per-route reach a knob's ring draws (`ModDisplay::reachLo` /
// `reachHi`, the same polarity and transfer reads as `DeviceControl::display`), so the two cannot disagree about one route.
// The result is a fraction of the control's route span (`device::routeSpanOf`), as an amount is — for a 0..1 control that is its own units — signed, and
// NOT clamped to the range.

namespace feathers::backplane {

struct RouteReach {
	float lo = 0.0f;
	float hi = 0.0f;
	/// How many routes reach the control (a route of amount 0 is not a route, so this is the count of live ones).
	int routes = 0;
};

/// ONE ROUTE'S SHARE OF THE REACH, added to `sum`: its amount times its curve's extremes over what its source can say now.
inline void addRouteReach(RouteReach& sum, float amount, Transfer transfer, bool bipolarNow) {
	if (amount == 0.0f) {
		return;
	}
	device::ModDisplay one;
	one.bipolar = bipolarNow;
	device::applyTransferToDisplay(one, transfer);
	const float a = amount * one.reachLo();
	const float b = amount * one.reachHi();
	sum.lo += std::min(a, b);
	sum.hi += std::max(a, b);
	++sum.routes;
}

[[nodiscard]] inline RouteReach routeReachInto(const DeviceHost& host, Destination destination) {
	struct Walk {
		const DeviceHost* host;
		Destination destination;
		RouteReach sum;
	} walk { &host, destination, {} };
	host.forEachRouteInto(destination, &walk, [](void* ctx, Source s) {
		auto* w = static_cast<Walk*>(ctx);
		addRouteReach(w->sum, w->host->routeAmount(s, w->destination), w->host->routeTransfer(s, w->destination), w->host->sourceIsBipolarNow(s));
	});
	return walk.sum;
}

} // namespace feathers::backplane
