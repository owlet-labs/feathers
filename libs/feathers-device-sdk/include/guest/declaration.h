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
 * LEVEL 3, SELF-DESCRIPTION: a plugin declares its controls and modulation sources in a host's terms, so that a host can treat it
 * as a device of its own instead of a list of parameters: every control a destination by a key of the plugin's choosing, saved by
 * that key, with its kind, range, steps or choices, and whether it is stereo, may be pushed past its range, or only matters while
 * another control stands somewhere. The family's rule is at the top of `param_mod_display.h`; this level needs no other: its sources hand
 * their values through its own table.
 * A host sends what it knows about a declared control through the events of `control_events.h`.
 *
 * THE PLUGIN'S SIDE is a table the host reads on its main thread. THE DECLARATION IS A LEDGER: a key names a meaning. Rename a
 * control and keep its key; change what its number means and give it a new key, listing the old one as retired. A host may refuse a
 * declaration that breaks these rules, and says why. WHAT A HOST DOES NOT KNOW it passes over and takes the rest: a control of a kind
 * it does not know is left out (still the parameter it is, if it is one, and a gate on it is dropped; the others keep their indices), a
 * unit it does not know reads as a plain number, a flag it does not know is ignored.
 *
 * FORMATS. The tables and records are format-independent: plain data and calls on each table's own context. The id string below is
 * the CLAP binding: the plugin returns its table from `clap_plugin.get_extension(OPTIN_EXT_DECLARATION)`.
 *
 * WITHOUT IT: a host sees the plugin's parameters, as any host does.
 *
 * DRAFT. A revision that changes meaning takes a new number.
 */

#ifndef OPTIN_DECLARATION_H
#define OPTIN_DECLARATION_H

#include "guest/opt_in.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPTIN_EXT_DECLARATION "com.owletrecords.opt-in.declaration.draft/2"

/* THE LONGEST KEY, terminator included. A key is `[a-z0-9_.]`, unique among a plugin's controls (and, apart, among its sources). */
#define OPTIN_KEY_SIZE 64

/* WHAT A CONTROL IS (`optin_control_info.kind`). */
#define OPTIN_CONTROL_NUMBER 0u /* min .. max */
#define OPTIN_CONTROL_SWITCH 1u /* off (0) or on (1) */
#define OPTIN_CONTROL_CHOICE 2u /* one of `choices` names, 0 .. choices-1 */

/* WHAT ELSE IS TRUE OF IT (`optin_control_info.flags`). */
/* A host's modulation may be routed onto it. */
#define OPTIN_CONTROL_MODULATABLE (1u << 0)
/* It takes whole numbers only. */
#define OPTIN_CONTROL_STEPPED (1u << 1)
/* It takes a left and a right offset: a host that honours that (OPTIN_DECLARATION_HOST_STEREO) lets a stereo modulation reach each ear apart. On a
 * control without this flag, and from a host without that one, the two are equal: what the modulation says to the left ear. Only a control that takes
 * modulation can be stereo. */
#define OPTIN_CONTROL_STEREO (1u << 2)
/* [min, max] is a knob's travel and not the limit: an offset may carry it past either end, and the plugin bounds it. */
#define OPTIN_CONTROL_UNBOUNDED (1u << 3)

/* HOW A NUMBER IS SAID (`optin_control_info.unit`). */
#define OPTIN_UNIT_NUMBER 0u
#define OPTIN_UNIT_PERCENT 1u /* 0 .. 1 shown as per cent */
#define OPTIN_UNIT_HERTZ 2u
#define OPTIN_UNIT_SECONDS 3u
#define OPTIN_UNIT_DECIBEL 4u

/* No parameter, no gate. */
#define OPTIN_NONE 0xFFFFFFFFu

/* ONE CONTROL. The host sets `size` before the call; the plugin writes at most that many bytes and sets `size`. */
typedef struct optin_control_info {
	uint32_t size;
	uint32_t kind;
	uint32_t flags;
	uint32_t unit;
	double min;
	double max;
	double def;
	/* How many choices (OPTIN_CONTROL_CHOICE only). */
	uint32_t choices;
	/* This control matters only while control `gate` (an index below 32, or OPTIN_NONE) stands on a value whose bit is in `gate_mask`. */
	uint32_t gate;
	uint32_t gate_mask;
	/* The plugin parameter this control is, in the format's own parameter ids, or OPTIN_NONE for a control that is no parameter. A control that is one is
	 * in that parameter's units (`min` and `max` the parameter's own): what a host saved under the parameter before it was declared carries over to the
	 * control. A host goes on offering, beside the declared controls, every parameter none of them is. */
	uint32_t param_id;
	char key[OPTIN_KEY_SIZE];
	char name[OPTIN_NAME_SIZE];
	char tooltip[OPTIN_NAME_SIZE];
} optin_control_info;

/* WHAT A SOURCE IS (`optin_source_info.flags`): -1 .. 1 resting at 0, and a left and right pair. */
#define OPTIN_SOURCE_BIPOLAR (1u << 0)
#define OPTIN_SOURCE_STEREO (1u << 1)

/* ONE MODULATION SOURCE. Its value comes through the table's `source_values`, in the order the sources are listed. */
typedef struct optin_source_info {
	uint32_t size;
	uint32_t flags;
	char key[OPTIN_KEY_SIZE];
	char name[OPTIN_NAME_SIZE];
} optin_source_info;

/* THE PLUGIN'S SIDE. `size` is `sizeof(optin_plugin_declaration)` as the plugin was built; `ctx` is passed back unchanged.
 * Everything but `source_values` is [main-thread]; what it describes is fixed for the plugin instance's life. */
typedef struct optin_plugin_declaration {
	uint32_t size;
	void* ctx;
	uint32_t (*control_count)(void* ctx);
	bool (*control_info)(void* ctx, uint32_t index, optin_control_info* out);
	/* The name of choice `choice` of control `index`, terminated, into at most `capacity` bytes. */
	bool (*choice_name)(void* ctx, uint32_t index, uint32_t choice, char* out, uint32_t capacity);
	uint32_t (*source_count)(void* ctx);
	bool (*source_info)(void* ctx, uint32_t index, optin_source_info* out);
	/* THE SOURCES' VALUES NOW, written to `out` in order (two for a stereo source, left then right), at most `capacity`; returns how many it
	 * wrote. A unipolar source says 0..1, a bipolar one -1..1, as it stands at the END of the process call just made; a host may clamp past that,
	 * may read a stereo source's left value alone, and holds each until the next call. The host calls it right after each process call, on the
	 * same thread. It allocates nothing, takes no lock, and calls nothing back. Without it the sources rest at 0.
	 * [audio-thread] */
	uint32_t (*source_values)(void* ctx, float* out, uint32_t capacity);
	/* KEYS THAT ONCE NAMED SOMETHING AND DO NO LONGER: never to be reused. */
	uint32_t (*retired_count)(void* ctx);
	bool (*retired_key)(void* ctx, uint32_t index, char* out, uint32_t capacity);
} optin_plugin_declaration;

/* THE HOST'S SIDE: what it honours of a declaration. What it does not honour still works, read the simpler way, and a host without the table honours
 * none of these. The plugin asks for it through the format's own query (CLAP: `clap_host.get_extension(OPTIN_EXT_DECLARATION_HOST)`). */
#define OPTIN_EXT_DECLARATION_HOST "com.owletrecords.opt-in.declaration-host.draft/1"

/* A control declared STEREO is given each ear apart: `left` and `right` of its modulation events (`control_events.h`) differ under a stereo
 * modulation. */
#define OPTIN_DECLARATION_HOST_STEREO (1u << 0)
/* What the plugin's editor does to a declared control is taken: the gesture and value events of `control_events.h`. */
#define OPTIN_DECLARATION_HOST_EDITS (1u << 1)

/* `size` is `sizeof(optin_host_declaration)` as the host was built; `ctx` is the host's. */
typedef struct optin_host_declaration {
	uint32_t size;
	void* ctx;
	/* What it honours, fixed for the plugin's life (OPTIN_DECLARATION_HOST_*). */
	uint32_t flags;
} optin_host_declaration;

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_DECLARATION_H */
