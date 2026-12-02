/*
 * Copyright © 2026 Owlet Records
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the Feathers Device SDK, which is MIT-licensed (see LICENSE in the SDK's
 * root) so that devices of any licence, open or closed, may build against it. Feathers itself,
 * which vendors this SDK, is GPL-3.0-or-later.
 */

/*
 * ALPHA. This extension is a draft: it may change without notice, and a plugin built against an earlier draft gets no fallback. Do not ship a plugin
 * against it yet.
 *
 * These headers are MIT-licensed. A plugin that talks to Feathers only through CLAP and these headers is covered by the additional permission in
 * LICENSE-EXCEPTION.md at the root of the Feathers repository.
 */

/*
 * PARAM MOD DISPLAY, THE PLUGIN'S SIDE: the calls a plugin makes to draw a host's modulation on its own widgets and to take part
 * in the host's assign, in plain C with no dependency beyond the C standard library and its sibling `param_mod_display.h` (the
 * extension's declaration). It draws nothing; `param_mod_display_draw.h` has optional colour and geometry helpers.
 *
 *   - FETCH the host's table, once, WHEN THE EDITOR IS MADE, ON THE MAIN THREAD (a format's extension query is a main-thread call;
 *     the editor's own thread then uses the table): through CLAP from the `clap_host` the plugin was given
 *     (`optin_param_mod_display_from_clap`, the one place this header knows a format).
 *   - KNOW EACH WIDGET'S PARAMETER ID. Which parameter a widget draws is the plugin framework's to say (CLAP: the `clap_id` its
 *     params extension declares, which a framework may derive, for instance by hashing a string id). It is the first cost an
 *     author pays, before any line of this header is used.
 *   - READ the records when the host's generation moved (`optin_pmd_generation`): all the editor's dials at once
 *     (`optin_pmd_read_many`, one snapshot), or one (`optin_pmd_read`). An editor may cache by the generation everything but
 *     the live values, which it reads each frame (`param_mod_display.h`, CACHING). Without the extension a read answers a quiet
 *     record (nothing mapped, no reach, not assigning), so a widget draws as it always did.
 *   - DRAWING FROM THE HOST'S BASE (`optin_pmd_draws_from_base`): say it once for each such parameter, when the editor is made.
 *   - THE ASSIGN CLICK (`optin_pmd_assign_click`): call it on a press, before starting a value edit; true means the click is the
 *     host's (a pick, or nothing on a bound parameter) and the widget starts no edit.
 *
 * Every call is as thread-safe as the extension's (see `param_mod_display.h`): any thread but the audio thread.
 */

#ifndef OPTIN_PARAM_MOD_DISPLAY_GUEST_H
#define OPTIN_PARAM_MOD_DISPLAY_GUEST_H

#include "guest/param_mod_display.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------------------------------------------------------------------------------------------------------------- */
/* FETCH                                                                                                                  */
/* ---------------------------------------------------------------------------------------------------------------------- */

/* CLAP's host struct, by its tag only, so this header needs nothing of CLAP's; it is the same type as `clap_host_t`. */
struct clap_host;

/* THE FIRST FIELDS OF CLAP'S `clap_host`, as its ABI fixes them for every CLAP 1.x (`clap/host.h`): version, data, four
 * strings, then `get_extension`. Declared here so this header needs nothing of CLAP's; only `get_extension` is read. */
typedef struct optin_pmd_clap_host_prefix_ {
	uint32_t clap_version[3];
	void* host_data;
	const char* name;
	const char* vendor;
	const char* url;
	const char* version;
	const void* (*get_extension)(const struct clap_host* host, const char* extension_id);
} optin_pmd_clap_host_prefix_;

/* WHETHER A TABLE HOLDS WHAT EVERY HOST OF THIS DRAFT HAS, the calls through `assign_click` (a shorter or partial table is treated as
 * none). WHAT CAME AFTER IS ASKED FOR ENTRY BY ENTRY by its own helper, so that a plugin built with a newer header keeps all an older
 * host offers: never test a host's table against this header's whole struct. */
static inline const optin_host_param_mod_display* optin_pmd_complete_(const optin_host_param_mod_display* ext) {
	if (ext == NULL || ext->size < offsetof(optin_host_param_mod_display, assign_click) + sizeof(ext->assign_click) || ext->generation == NULL || ext->get == NULL
	    || ext->get_many == NULL || ext->get_colors == NULL || ext->assign_click == NULL) {
		return NULL;
	}
	return ext;
}

/* THE CLAP BINDING: THE HOST'S TABLE, or null when it has none. `host` is the plugin's `const clap_host_t*`. Main thread, as
 * `get_extension` is: once, at the plugin's init or when its editor is made, and keep the pointer. */
static inline const optin_host_param_mod_display* optin_param_mod_display_from_clap(const struct clap_host* host) {
	if (host == NULL) {
		return NULL;
	}
	const void* (*get)(const struct clap_host*, const char*) = NULL;
	memcpy(&get, (const char*)host + offsetof(optin_pmd_clap_host_prefix_, get_extension), sizeof(get));
	if (get == NULL) {
		return NULL;
	}
	const optin_host_param_mod_display* ext = optin_pmd_complete_((const optin_host_param_mod_display*)get(host, OPTIN_EXT_PARAM_MOD_DISPLAY));
	/* An older host knows the table under the number before: the same one, with fewer entries. */
	return ext != NULL ? ext : optin_pmd_complete_((const optin_host_param_mod_display*)get(host, OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE));
}

/* ---------------------------------------------------------------------------------------------------------------------- */
/* READ                                                                                                                   */
/* ---------------------------------------------------------------------------------------------------------------------- */

/* THE HOST'S GENERATION, or 0 without the extension (a host's is never 0, so a widget that redraws when it differs from the
 * last one it drew at draws once and then rests). */
static inline uint64_t optin_pmd_generation(const optin_host_param_mod_display* ext) {
	return ext != NULL ? ext->generation(ext->ctx) : 0u;
}

/* PARAMETER `param_id` INTO `out`, which is always left whole: the host's record, or a quiet one (flags 0, reach 0, no control,
 * no optional values) when there is no extension or the host has nothing to say. True only when the host answered. A quiet
 * record draws nothing beyond what the widget draws today. */
static inline bool optin_pmd_read(const optin_host_param_mod_display* ext, uint32_t param_id, optin_param_mod_display* out) {
	memset(out, 0, sizeof(*out));
	out->size = (uint32_t)sizeof(*out);
	out->host_control = -1;
	if (ext == NULL) {
		return false;
	}
	if (!ext->get(ext->ctx, param_id, out)) {
		memset(out, 0, sizeof(*out));
		out->size = (uint32_t)sizeof(*out);
		out->host_control = -1;
		return false;
	}
	return true;
}

/* PARAMETERS `ids[0..n)` INTO `out[0..n)`, from one snapshot; every record is left whole (quiet when there is no extension or the
 * host has nothing to say). True only when the host answered. */
static inline bool optin_pmd_read_many(const optin_host_param_mod_display* ext, const uint32_t* ids, uint32_t n, optin_param_mod_display* out) {
	for (uint32_t i = 0; i < n; ++i) {
		memset(&out[i], 0, sizeof(out[i]));
		out[i].size = (uint32_t)sizeof(out[i]);
		out[i].host_control = -1;
	}
	if (ext == NULL || n == 0) {
		return false;
	}
	if (!ext->get_many(ext->ctx, ids, n, out)) {
		for (uint32_t i = 0; i < n; ++i) {
			memset(&out[i], 0, sizeof(out[i]));
			out[i].size = (uint32_t)sizeof(out[i]);
			out[i].host_control = -1;
		}
		return false;
	}
	return true;
}

/* A PRESS ON PARAMETER `param_id`: true when the host took it as the user's pick (start no edit), false otherwise (handle the
 * press as always). Always false without the extension. */
static inline bool optin_pmd_assign_click(const optin_host_param_mod_display* ext, uint32_t param_id) {
	return ext != NULL && ext->assign_click(ext->ctx, param_id);
}

/* THIS EDITOR DRAWS PARAMETER `param_id`'s CONTROL FROM THE RECORD'S BASE (see `draws_from_base`): once per such parameter. False with a host that has
 * no such entry. */
static inline bool optin_pmd_draws_from_base(const optin_host_param_mod_display* ext, uint32_t param_id) {
	if (ext == NULL || ext->size < offsetof(optin_host_param_mod_display, draws_from_base) + sizeof(ext->draws_from_base) || ext->draws_from_base == NULL) {
		return false;
	}
	ext->draws_from_base(ext->ctx, param_id);
	return true;
}

/* A DRAG ON PARAMETER `param_id` (see `assign_drag`): true when the host takes it. False without the extension, and with a host
 * that has no such entry (then send the press to `optin_pmd_assign_click`). */
static inline bool optin_pmd_assign_drag(const optin_host_param_mod_display* ext, uint32_t param_id, uint32_t phase, double travel) {
	return ext != NULL && ext->size >= offsetof(optin_host_param_mod_display, assign_drag) + sizeof(ext->assign_drag) && ext->assign_drag != NULL
	       && ext->assign_drag(ext->ctx, param_id, phase, travel);
}

/* ---------------------------------------------------------------------------------------------------------------------- */
/* A DECLARED CONTROL, BY KEY (a parameter or not)                                                                        */
/* ---------------------------------------------------------------------------------------------------------------------- */

/* THE CONTROL `key` INTO `out`, left whole as `optin_pmd_read` leaves it. True only when the host answered: false without the extension, with a host
 * that has no such entry, and for a key it knows no control by. */
static inline bool optin_pmd_read_control(const optin_host_param_mod_display* ext, const char* key, optin_param_mod_display* out) {
	memset(out, 0, sizeof(*out));
	out->size = (uint32_t)sizeof(*out);
	out->host_control = -1;
	if (ext == NULL || ext->size < offsetof(optin_host_param_mod_display, get_control) + sizeof(ext->get_control) || ext->get_control == NULL) {
		return false;
	}
	if (!ext->get_control(ext->ctx, key, out)) {
		memset(out, 0, sizeof(*out));
		out->size = (uint32_t)sizeof(*out);
		out->host_control = -1;
		return false;
	}
	return true;
}

/* `optin_pmd_assign_click` and `optin_pmd_assign_drag` on the control `key`. */
static inline bool optin_pmd_assign_click_control(const optin_host_param_mod_display* ext, const char* key) {
	return ext != NULL && ext->size >= offsetof(optin_host_param_mod_display, assign_click_control) + sizeof(ext->assign_click_control)
	       && ext->assign_click_control != NULL && ext->assign_click_control(ext->ctx, key);
}

static inline bool optin_pmd_assign_drag_control(const optin_host_param_mod_display* ext, const char* key, uint32_t phase, double travel) {
	return ext != NULL && ext->size >= offsetof(optin_host_param_mod_display, assign_drag_control) + sizeof(ext->assign_drag_control)
	       && ext->assign_drag_control != NULL && ext->assign_drag_control(ext->ctx, key, phase, travel);
}

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_PARAM_MOD_DISPLAY_GUEST_H */
