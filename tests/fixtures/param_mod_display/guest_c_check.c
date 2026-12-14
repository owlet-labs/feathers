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

/* THE GUEST HEADER COMPILED AS C (C99, no C++), as a plugin written in C, or a binding generator, would compile it: every helper
 * called once, and the answers handed back for the C++ case to check. */

#include "guest/declared_display.h"
#include "guest/param_mod_display_draw.h"
#include "guest/param_mod_display_vst3.h"

#include <string.h>

typedef struct optin_pmd_c_answers {
	float angle_mid;
	float from;
	float to;
	float lo;
	float hi;
	float x0;
	float x1;
	float glow_armed;
	int fetched_null;
	int read_quiet;
	int colors_fallback;
	int click_refused;
	uint32_t record_size;
	int vst3_null;
} optin_pmd_c_answers;

void optin_pmd_c_check(optin_pmd_c_answers* out) {
	out->angle_mid = optin_pmd_angle(0.5f);
	optin_pmd_arc(0.75f, 0.25f, &out->from, &out->to);
	optin_param_mod_display r;
	memset(&r, 0, sizeof(r));
	r.size = (uint32_t)sizeof(r);
	r.reach_lo_norm = -0.25;
	r.reach_hi_norm = 0.125;
	(void)optin_pmd_reach_span(0.5f, &r, &out->lo, &out->hi);
	optin_pmd_track_span(0.25f, 0.75f, 200.0f, &out->x0, &out->x1);
	out->glow_armed = optin_pmd_glow(OPTIN_PARAM_MOD_DISPLAY_ASSIGNING | OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE);
	const optin_host_param_mod_display* ext = optin_param_mod_display_from_clap(NULL);
	out->fetched_null = ext == NULL;
	optin_param_mod_display d;
	out->read_quiet = !optin_pmd_read(ext, 7u, &d) && d.flags == 0u && d.host_control == -1 && d.reach_hi == 0.0 && d.value_flags == 0u;
	out->record_size = d.size;
	optin_param_mod_display_colors c;
	out->colors_fallback = !optin_pmd_colors(ext, &c) && c.mapped.red == 0x2A && c.modulated.blue == 0xF2;
	out->click_refused = !optin_pmd_assign_click(ext, 7u);
	(void)optin_pmd_generation(ext);
	{
		optin_pmd_vst3_ref ref;
		ref.source = NULL;
		out->vst3_null = optin_param_mod_display_from_vst3(NULL, &ref) == NULL && ref.source == NULL;
		optin_pmd_vst3_release(&ref);
	}
}
