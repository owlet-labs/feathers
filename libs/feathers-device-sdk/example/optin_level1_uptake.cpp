/*
 * Copyright © 2026 Owlet Records
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the Feathers Device SDK, which is MIT-licensed (see LICENSE in the SDK's root).
 *
 * THE C++ CODE OF docs/sdk/opt-in-level-1.md, compiled and called by tests/test_opt_in_guide.cpp. The guide's fenced blocks are copies of what stands between the
 * [snippet:begin ...] and [snippet:end ...] lines below, and that test fails if either side drifts from the other. Edit both together.
 */

#include <stdint.h>

// [snippet:begin cpp-find]
#include "guest/param_mod_display_guest.h"
#include "guest/param_mod_display_draw.h"

// At plugin init, with the host the plugin was given. Null means the host offers nothing: draw as you always have.
const optin_host_param_mod_display* findHostDisplay(const clap_host* host) {
	return optin_param_mod_display_from_clap(host);
}
// [snippet:end cpp-find]

// [snippet:begin cpp-frame]
struct Ring {
	float from; // radians, for a rotary
	float to;
};

// Each frame, for one dial whose position is the parameter's normalised value (baseNorm). False: the host's modulation reaches nowhere.
bool readRing(const optin_host_param_mod_display* ext, uint32_t paramId, float baseNorm, float* glow, Ring* ring) {
	optin_param_mod_display d;
	optin_pmd_read(ext, paramId, &d); // always leaves d whole
	*glow = optin_pmd_glow(d.flags);  // 0..1, strongest where a click would bind
	float lo, hi;
	if (!optin_pmd_reach_span(baseNorm, &d, &lo, &hi)) { // dial positions 0..1, lo <= hi
		return false;
	}
	optin_pmd_arc(lo, hi, &ring->from, &ring->to);
	return true;
}

// The host's colours for the ring, the glow and the mapped mark, or the SDK's own when there is no host.
optin_param_mod_display_colors hostColours(const optin_host_param_mod_display* ext) {
	optin_param_mod_display_colors colours {};
	(void)optin_pmd_colors(ext, &colours);
	return colours;
}
// [snippet:end cpp-frame]

// [snippet:begin cpp-hand]
// A press on a control. True: the click is the host's, so start no value edit and send no gesture.
bool pressOnControl(const optin_host_param_mod_display* ext, uint32_t paramId) {
	return optin_pmd_assign_click(ext, paramId);
}

// A drag, if the user may set how much the host's source moves the parameter: OPTIN_PMD_DRAG_BEGIN on the press, _MOVE as the pointer goes, _END on release.
// travel is how far the whole drag has come as a share of the parameter's range, up positive (0 on BEGIN). True on BEGIN: the drag is the host's.
bool dragOnControl(const optin_host_param_mod_display* ext, uint32_t paramId, uint32_t phase, double travel) {
	return optin_pmd_assign_drag(ext, paramId, phase, travel);
}

// Once per parameter whose control you draw from the record's base.
void controlDrawnFromBase(const optin_host_param_mod_display* ext, uint32_t paramId) {
	(void)optin_pmd_draws_from_base(ext, paramId);
}
// [snippet:end cpp-hand]
