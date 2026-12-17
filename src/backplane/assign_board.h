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

#pragma once

#include "backplane/endpoint.h"
#include "device/registry.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>

// WHAT A HOST SAYS OF MODULATION ASSIGNING TO A DEVICE THAT ASKS (`LeafServices::assignState`, `assignRoute`).
//
// Both hosts (Feathers' bridge and the rack's) keep the same small board and make a route the same way, so the board and
// the route-making are written once here over the three calls the two bridges spell alike. The editor tells the board
// (which source is armed, whether Escape ended an assign, whether Alt pauses it); a device asks. MESSAGE THREAD throughout.
namespace feathers::backplane {

/// THE TOKEN A DEVICE SEES FOR A SOURCE: the source's two words, one added, so that 0 is "none" and the host's own first source
/// (device 0, index 0) is not. A device compares tokens and hands one back; it never reads one.
[[nodiscard]] constexpr uint64_t assignToken(Source s) noexcept {
	return ((static_cast<uint64_t>(s.device) << 32) | s.index) + 1u;
}
/// THE SOURCE A TOKEN NAMES, or nothing for 0.
[[nodiscard]] constexpr std::optional<Source> assignSource(uint64_t token) noexcept {
	if (token == 0) {
		return std::nullopt;
	}
	const uint64_t raw = token - 1u;
	return Source { static_cast<DeviceInstanceId>(raw >> 32), static_cast<uint32_t>(raw & 0xFFFFFFFFu) };
}

class AssignBoard {
public:
	/// HOW AN ASSIGNED ROUTE REACHES THE EDITOR'S ONE HISTORY: called once per route made or replaced, with the amount before (0 for a
	/// new route) and after. Null while no editor is open: the route is made and there is no step to undo it by.
	using Recorder = std::function<void(device::AssignWriter write, float before, float after)>;

	/// WHAT THE EDITOR SAYS NOW: the armed source (none for no assigning), whether an Escape just ended one (counted), and whether
	/// a held Alt pauses it.
	void set(std::optional<Source> armed, bool cancelled, bool paused) noexcept {
		state_.source = armed.has_value() ? assignToken(*armed) : 0;
		state_.paused = paused ? 1u : 0u;
		if (cancelled) {
			++state_.cancels;
		}
	}
	[[nodiscard]] device::AssignState state() const noexcept { return state_; }
	/// What `LeafServices::assignState` answers: no more than the caller's `size` bytes are written.
	bool read(device::AssignState* out) const noexcept {
		if (out == nullptr || out->size < sizeof(uint32_t)) {
			return false;
		}
		const uint32_t size = out->size;
		device::AssignState give = state_;
		give.size = size < sizeof(device::AssignState) ? size : static_cast<uint32_t>(sizeof(device::AssignState));
		std::memcpy(out, &give, give.size);
		return true;
	}

	void setRecorder(Recorder recorder) { recorder_ = std::move(recorder); }
	/// Whether a history took it (none while no editor is open).
	bool record(device::AssignWriter write, float before, float after) const {
		if (!recorder_) {
			return false;
		}
		recorder_(std::move(write), before, after);
		return true;
	}

	/// **A TOKEN CARRIED ONE HOST IN**: the source an outer host armed, as the host inside spells it (one more hop out). 0 stays 0. Written only when the caller's `size` holds
	/// the source.
	static void respellOneIn(device::AssignState* state) noexcept {
		if (state == nullptr || state->size < offsetof(device::AssignState, source) + sizeof(uint64_t)) {
			return;
		}
		if (const std::optional<Source> s = assignSource(state->source); s.has_value()) {
			state->source = assignToken(s->asOuter());
		}
	}

private:
	device::AssignState state_ {};
	Recorder recorder_;
};

/// **MAKE OR REPLACE ONE ROUTE FOR A DEVICE'S ASSIGN** (`LeafServices::assignRoute`) over a host that spells `mayRoute`,
/// `routeAmount`, the route gestures, `setRouteAmount`, `fragmentLife` and `recordAssign`. Refused with nothing written, nothing recorded: no source, a pair `mayRoute`
/// refuses (a control not the device's included), a depth that is not finite or is zero. An amount held already is no edit
/// (true, nothing recorded). The record is made after the write, so a history never holds a step that did not happen.
template <typename Host>
bool assignRouteOver(Host& host, DeviceInstanceId self, uint64_t token, size_t control, float depth) {
	const std::optional<Source> source = assignSource(token);
	if (!source.has_value() || !std::isfinite(depth) || depth == 0.0f || self == kNoInstance) {
		return false;
	}
	const Destination destination = Destination::control(self, control);
	if (!host.mayRoute(*source, destination)) {
		return false;
	}
	const float amount = std::clamp(depth, -device::kMaxAmount, device::kMaxAmount);
	const float before = host.routeAmount(*source, destination);
	if (before == amount) {
		return true;
	}
	host.beginRouteGesture();
	host.setRouteAmount(*source, destination, amount);
	host.endRouteGesture();
	if (host.routeAmount(*source, destination) != amount) {
		return false; // the host's own door said no after all (nothing was written)
	}
	// THE STEP OUTLIVES NOTHING IT NAMES: it writes through a weak half of the host's life, so an undo after the host is gone does nothing.
	host.recordAssign(
	    [h = &host, life = host.fragmentLife(), s = *source, destination](float a) {
		    if (life.expired()) {
			    return;
		    }
		    h->beginRouteGesture();
		    h->setRouteAmount(s, destination, a);
		    h->endRouteGesture();
	    },
	    before, amount);
	return true;
}

} // namespace feathers::backplane
