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
 * (Level 1, `param_mod_display.h`, is stable; this level is not.)
 */

/*
 * LEVEL 3, DECLARED DISPLAY: the host's modulation display for a control a plugin declares by KEY (`declaration.h`), a parameter or not, in the same record
 * level 1 gives for a parameter id (`param_mod_display.h`, which this header includes for that record and for `param_mod_display_guest.h`'s helpers).
 * A control's values are in its own units; it never has a `base` (the plugin's own value is it), and its `live_offset` stands alone.
 *
 * A host that has no declared controls does not offer the table; a plugin without it asks nothing about a key and draws what it drew before.
 */

#ifndef OPTIN_DECLARED_DISPLAY_H
#define OPTIN_DECLARED_DISPLAY_H

#include "guest/param_mod_display_guest.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The CLAP binding: the id a plugin passes to `clap_host.get_extension`. */
#define OPTIN_EXT_DECLARED_DISPLAY "com.owletrecords.opt-in.declared-display.draft/1"

typedef struct optin_host_declared_display {
	uint32_t size;
	void* ctx;

	/* THE RECORD OF THE DECLARED CONTROL `key` (terminated). False for a key the host knows no control by.
	 * [thread-safe] */
	bool (*get_control)(void* ctx, const char* key, optin_param_mod_display* out);

	/* `assign_click` and `assign_drag` (`param_mod_display.h`) FOR THE CONTROL `key`.
	 * [thread-safe] */
	bool (*assign_click_control)(void* ctx, const char* key);
	bool (*assign_drag_control)(void* ctx, const char* key, uint32_t phase, double travel);
} optin_host_declared_display;

/* THE CLAP BINDING: THE HOST'S TABLE, or null when it has none or a shorter one than every entry. Main thread, once; keep the pointer. */
static inline const optin_host_declared_display* optin_declared_display_from_clap(const struct clap_host* host) {
	if (host == NULL) {
		return NULL;
	}
	const void* (*get)(const struct clap_host*, const char*) = NULL;
	memcpy(&get, (const char*)host + offsetof(optin_pmd_clap_host_prefix_, get_extension), sizeof(get));
	if (get == NULL) {
		return NULL;
	}
	const optin_host_declared_display* ext = (const optin_host_declared_display*)get(host, OPTIN_EXT_DECLARED_DISPLAY);
	if (ext == NULL || ext->size < offsetof(optin_host_declared_display, assign_drag_control) + sizeof(ext->assign_drag_control) || ext->get_control == NULL
	    || ext->assign_click_control == NULL || ext->assign_drag_control == NULL) {
		return NULL;
	}
	return ext;
}

/* THE CONTROL `key` INTO `out`, left whole as `optin_pmd_read` leaves it. True only when the host answered: false without the table, and for a key it
 * knows no control by. */
static inline bool optin_declared_read(const optin_host_declared_display* ext, const char* key, optin_param_mod_display* out) {
	memset(out, 0, sizeof(*out));
	out->size = (uint32_t)sizeof(*out);
	out->host_control = -1;
	if (ext == NULL || !ext->get_control(ext->ctx, key, out)) {
		memset(out, 0, sizeof(*out));
		out->size = (uint32_t)sizeof(*out);
		out->host_control = -1;
		return false;
	}
	return true;
}

/* `optin_pmd_assign_click` and `optin_pmd_assign_drag` on the control `key`. */
static inline bool optin_declared_assign_click(const optin_host_declared_display* ext, const char* key) {
	return ext != NULL && ext->assign_click_control(ext->ctx, key);
}

static inline bool optin_declared_assign_drag(const optin_host_declared_display* ext, const char* key, uint32_t phase, double travel) {
	return ext != NULL && ext->assign_drag_control(ext->ctx, key, phase, travel);
}

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_DECLARED_DISPLAY_H */
