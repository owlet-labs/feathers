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
 *
 * These headers are MIT-licensed. A plugin that talks to Feathers only through CLAP and these headers is covered by the additional permission in
 * LICENSE-EXCEPTION.md at the root of the Feathers repository.
 */

/*
 * LEVEL 2, MOD OUTPUTS: a plugin publishes named modulation outputs, and a host routes them like its own modulators.
 * The family's rule is at the top of `param_mod_display.h`; this level needs nothing of level 1.
 *
 * THE PLUGIN'S SIDE declares its outputs (a stable id, a name, unipolar or bipolar, a stereo pair or not, a suggested colour) and
 * hands the host one value per output after each process call. THE HOST'S SIDE lets the plugin say its list changed.
 *
 * FORMATS. The tables and records are format-independent: plain data and calls on each table's own context. The id strings below are
 * the CLAP binding: the plugin returns its table from `clap_plugin.get_extension(OPTIN_EXT_MOD_OUTPUTS)`, the host its own from
 * `clap_host.get_extension(OPTIN_EXT_MOD_OUTPUTS_HOST)`.
 *
 * VALUES. A unipolar output says 0..1, a bipolar one -1..1; a host may clamp past that. A value is the output as it stands at the END
 * of the process call just made, in the plugin's OUTPUT time (aligned with its delayed audio when it reports latency). A host reads
 * them right after that call and may hold each until the next: one value per process call is the whole resolution. A value may
 * STAND STILL when what drives it does (a curve on the plugin's clock with no transport running, a trigger that never fires): a
 * host reads it as it stands, and neither side treats a value that does not move as an error.
 *
 * IDENTITY. An output's `id` is stable across versions of the plugin, as a CLAP parameter id is: a host saves routes by it, so an id
 * is never reused for an output that means something else. An output that goes away leaves a saved route standing at its rest value.
 *
 * WITHOUT IT: a plugin with no table publishes nothing, and one whose host lacks the extension runs exactly as it does today.
 */

#ifndef OPTIN_MOD_OUTPUTS_H
#define OPTIN_MOD_OUTPUTS_H

#include "guest/opt_in.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The CLAP binding: the plugin's table, and the host's. */
#define OPTIN_EXT_MOD_OUTPUTS "com.owletrecords.opt-in.mod-outputs.draft/2"
#define OPTIN_EXT_MOD_OUTPUTS_HOST "com.owletrecords.opt-in.mod-outputs-host.draft/2"

/* WHAT AN OUTPUT IS (`optin_mod_output_info.flags`). */
/* It says -1..1, rest at 0; without it, 0..1, rest at 0. */
#define OPTIN_MOD_OUTPUTS_BIPOLAR (1u << 0)
/* It is a stereo pair: it takes TWO consecutive values, left then right. */
#define OPTIN_MOD_OUTPUTS_STEREO (1u << 1)

/* ONE OUTPUT'S DECLARATION. The host sets `size` before the call; the plugin writes at most that many bytes and sets `size`. */
typedef struct optin_mod_output_info {
	uint32_t size;
	/* Stable across versions (see IDENTITY). */
	uint32_t id;
	uint32_t flags;
	/* A suggestion: a host may draw the output in its own colour instead. */
	optin_rgb8 color;
	/* Null-terminated UTF-8, for menus and labels. */
	char name[OPTIN_NAME_SIZE];
} optin_mod_output_info;

/* THE PLUGIN'S SIDE. `size` is `sizeof(optin_plugin_mod_outputs)` as the plugin was built: a host calls an entry only if it lies
 * within `size` and is not null. `ctx` is the plugin's, passed back unchanged. */
typedef struct optin_plugin_mod_outputs {
	uint32_t size;
	void* ctx;

	/* HOW MANY OUTPUTS. Fixed until the plugin calls the host's `changed`.
	 * [main-thread] */
	uint32_t (*count)(void* ctx);

	/* THE OUTPUT AT `index` (0 .. count-1), in the plugin's own order, which a host may use to prefill.
	 * [main-thread] */
	bool (*get_info)(void* ctx, uint32_t index, optin_mod_output_info* out);

	/* THE VALUES NOW, written to `out` in index order (two for a stereo output), at most `capacity`; returns how many it wrote. The
	 * host calls it right after each process call, on the same thread. It allocates nothing, takes no lock, and calls nothing back.
	 * [audio-thread] */
	uint32_t (*values)(void* ctx, float* out, uint32_t capacity);
} optin_plugin_mod_outputs;

/* WHAT THE HOST HONOURS (`optin_host_mod_outputs.flags`): a declaration it does not honour still works, read the simpler way (a stereo
 * output's left value only), so a plugin may read these and declare only what will be used. */
/* Both values of a stereo output reach their destinations, as a pair. */
#define OPTIN_MOD_OUTPUTS_HOST_STEREO (1u << 0)

/* THE HOST'S SIDE. `size` and `ctx` as above. */
typedef struct optin_host_mod_outputs {
	uint32_t size;
	void* ctx;
	/* What it honours, fixed for the plugin's life (OPTIN_MOD_OUTPUTS_HOST_*). */
	uint32_t flags;

	/* THE PLUGIN'S LIST CHANGED (count, ids, names or flags): the host reads it again soon, as it does `params.rescan`.
	 * [main-thread] */
	void (*changed)(void* ctx);
} optin_host_mod_outputs;

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_MOD_OUTPUTS_H */
