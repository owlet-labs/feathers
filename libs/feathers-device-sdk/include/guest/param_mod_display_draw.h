/*
 * Copyright © 2026 Owlet Records
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the Feathers Device SDK, which is MIT-licensed (see LICENSE in the SDK's
 * root) so that devices of any licence, open or closed, may build against it. Feathers itself,
 * which vendors this SDK, is GPL-3.0-or-later.
 */

/*
 * STABLE (v1). Level 1 is stable: the host will keep answering it through the 0.x line and one major version after. Records and the host table are
 * size-prefixed and append-only: a field may be added at the end, never moved, resized or reinterpreted, and a reader takes no more than the writer wrote.
 * A change of meaning is a new id, `.v2`, never an edit of this one. Levels 2 and 3 are alpha (see their headers).
 *
 * These headers are MIT-licensed. A plugin that talks to Feathers only through CLAP and these headers is covered by the additional permission in
 * LICENSE-EXCEPTION.md at the root of the Feathers repository.
 */

/*
 * PARAM MOD DISPLAY, DRAWING HELPERS, OPTIONAL: for a plugin that wants its marks to look like the host's own knobs. The host's colours with
 * fallbacks, a dial's geometry and the assign glow's strength. Nothing here talks to a host but the colour read; a widget with a look of its own
 * needs none of it (`param_mod_display_guest.h` has everything that does).
 */

#ifndef OPTIN_PARAM_MOD_DISPLAY_DRAW_H
#define OPTIN_PARAM_MOD_DISPLAY_DRAW_H

#include "guest/param_mod_display_guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* THE COLOURS A WIDGET USES WITHOUT A HOST'S: a teal for "a host drives this", and one blue for the reach ring and the glow. */
#define OPTIN_PMD_FALLBACK_MAPPED_RGB 0x2AB7A8u
#define OPTIN_PMD_FALLBACK_MODULATED_RGB 0x92A4F2u
#define OPTIN_PMD_FALLBACK_ARMED_RGB 0x92A4F2u
#define OPTIN_PMD_FALLBACK_LEFT_RGB 0x3FD0FFu
#define OPTIN_PMD_FALLBACK_RIGHT_RGB 0xFF5FD2u

static inline optin_rgb8 optin_pmd_rgb8(uint32_t rgb) {
	optin_rgb8 c;
	c.red = (uint8_t)((rgb >> 16) & 0xFFu);
	c.green = (uint8_t)((rgb >> 8) & 0xFFu);
	c.blue = (uint8_t)(rgb & 0xFFu);
	c.reserved = 0;
	return c;
}

/* THE HOST'S COLOURS INTO `out`, or the fallbacks; true when they are the host's. */
static inline bool optin_pmd_colors(const optin_host_param_mod_display* ext, optin_param_mod_display_colors* out) {
	out->size = (uint32_t)sizeof(*out);
	out->mapped = optin_pmd_rgb8(OPTIN_PMD_FALLBACK_MAPPED_RGB);
	out->modulated = optin_pmd_rgb8(OPTIN_PMD_FALLBACK_MODULATED_RGB);
	out->armed = optin_pmd_rgb8(OPTIN_PMD_FALLBACK_ARMED_RGB);
	out->left = optin_pmd_rgb8(OPTIN_PMD_FALLBACK_LEFT_RGB);
	out->right = optin_pmd_rgb8(OPTIN_PMD_FALLBACK_RIGHT_RGB);
	if (ext == NULL) {
		return false;
	}
	optin_param_mod_display_colors got = *out; /* a role an older host does not write stays the fallback */
	if (!ext->get_colors(ext->ctx, &got) || got.size < offsetof(optin_param_mod_display_colors, armed) + sizeof(got.armed)) {
		return false;
	}
	*out = got;
	return true;
}

/* ---------------------------------------------------------------------------------------------------------------------- */
/* GEOMETRY (pure: no host, no state)                                                                                     */
/* ---------------------------------------------------------------------------------------------------------------------- */

static inline float optin_pmd_clamp01_(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* THE REACH ON A DIAL WHOSE POSITION IS THE PARAMETER'S NORMALISED VALUE (the common case): from `base_norm + reach_lo_norm` to
 * `base_norm + reach_hi_norm`, each end clamped to 0..1, `*lo <= *hi`. False (and both ends at the base) when nothing modulates it.
 * `base_norm` is the widget's own unmodulated position. */
static inline bool optin_pmd_reach_span(float base_norm, const optin_param_mod_display* d, float* lo, float* hi) {
	const float at = optin_pmd_clamp01_(base_norm);
	*lo = at;
	*hi = at;
	if (d == NULL || (d->reach_lo_norm == 0.0 && d->reach_hi_norm == 0.0)) {
		return false;
	}
	const float a = optin_pmd_clamp01_((float)((double)base_norm + d->reach_lo_norm));
	const float b = optin_pmd_clamp01_((float)((double)base_norm + d->reach_hi_norm));
	*lo = a < b ? a : b;
	*hi = a < b ? b : a;
	return *hi > *lo;
}

/* THE REACH ON A DIAL THAT DRAWS IN A DISPLAY MAPPING OF ITS OWN: `to_dial(user, value)` turns a value in the plugin's units into
 * the dial's 0..1 position, and the reach's two ends, `base + reach_lo` and `base + reach_hi`, are put through it (then clamped,
 * `*lo <= *hi`). EXAMPLE: a gain dial drawn linearly in dB over -60..+60 whose parameter is a linear gain passes a `to_dial` of
 * `(20 * log10(value) + 60) / 120`; the normalised reach would put that arc where the parameter's own skew puts it, not the dial's.
 * False (and both ends at the base's position) when nothing modulates it. */
static inline bool optin_pmd_reach_span_mapped(double base, const optin_param_mod_display* d, float (*to_dial)(void* user, double value), void* user,
                                               float* lo, float* hi) {
	const float at = optin_pmd_clamp01_(to_dial(user, base));
	*lo = at;
	*hi = at;
	if (d == NULL || (d->reach_lo == 0.0 && d->reach_hi == 0.0)) {
		return false;
	}
	const float a = optin_pmd_clamp01_(to_dial(user, base + d->reach_lo));
	const float b = optin_pmd_clamp01_(to_dial(user, base + d->reach_hi));
	*lo = a < b ? a : b;
	*hi = a < b ? b : a;
	return *hi > *lo;
}

/* THE ROTARY SWEEP: 270 degrees with the gap at the bottom, normalised 0 at seven o'clock, 0.5 straight up, 1 at five o'clock.
 * Angles in radians in screen convention: 0 at three o'clock, positive clockwise (y grows downward). Straight up is -pi/2. */
#define OPTIN_PMD_PI_F 3.14159265358979323846f
#define OPTIN_PMD_ARC_UP (-0.5f * OPTIN_PMD_PI_F)
#define OPTIN_PMD_HALF_SWEEP (0.75f * OPTIN_PMD_PI_F)

/* THE ANGLE OF NORMALISED VALUE `v` (clamped) on the sweep: -5pi/4 at 0, pi/4 at 1. Add 2pi for a convention whose start is
 * +3pi/4 (135 degrees); the point drawn is the same. */
static inline float optin_pmd_angle(float v) {
	return OPTIN_PMD_ARC_UP - OPTIN_PMD_HALF_SWEEP + 2.0f * OPTIN_PMD_HALF_SWEEP * optin_pmd_clamp01_(v);
}

/* THE ARC FROM NORMALISED `lo` TO `hi` (clamped; either order): its start and end angles, `*from <= *to`. A widget whose arc call
 * takes a centre and a half extent passes `(from + to) / 2` and `(to - from) / 2`. */
static inline void optin_pmd_arc(float lo, float hi, float* from, float* to) {
	const float a = optin_pmd_angle(lo);
	const float b = optin_pmd_angle(hi);
	*from = a < b ? a : b;
	*to = a < b ? b : a;
}

/* THE LINEAR SPAN FROM NORMALISED `lo` TO `hi` along a track `length` long, from its minimum end: `*x0 <= *x1`. A vertical
 * slider whose minimum is at the bottom draws from `length - *x1` to `length - *x0`. */
static inline void optin_pmd_track_span(float lo, float hi, float length, float* x0, float* x1) {
	const float a = optin_pmd_clamp01_(lo) * length;
	const float b = optin_pmd_clamp01_(hi) * length;
	*x0 = a < b ? a : b;
	*x1 = a < b ? b : a;
}

/* HOW STRONGLY A CONTROL GLOWS, 0..1, from its flags: not at all unless the host is assigning; at FULL strength where a click
 * would bind (ASSIGNABLE: the place to click); at `OPTIN_PMD_GLOW_BOUND` on a parameter already bound
 * included (a click there changes nothing; the glow says "a host control is here"). */
#define OPTIN_PMD_GLOW_BOUND 0.34f
static inline float optin_pmd_glow(uint32_t flags) {
	if ((flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNING) == 0u) {
		return 0.0f;
	}
	if ((flags & OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE) != 0u) {
		return 1.0f;
	}
	return (flags & OPTIN_PARAM_MOD_DISPLAY_MAPPED) != 0u ? OPTIN_PMD_GLOW_BOUND : 0.0f;
}

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_PARAM_MOD_DISPLAY_DRAW_H */
