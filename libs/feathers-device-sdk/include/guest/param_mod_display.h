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
 */

/*
 * THE OPT-IN, AND HOW A LEVEL IS ADDED (this rule holds for every header of the family):
 *   1. A level's headers are under guest/: its tables in plain C and, where it has them, helpers and events of its own (level 1:
 *      `param_mod_display.h`, `_guest.h`, `_draw.h`; level 2: `mod_outputs.h`; level 3: `declaration.h`, `control_events.h`). Plain
 *      types more than one level uses live in `opt_in.h`, the only header a level may include that is not its own.
 *   2. Each of its ids is "com.owletrecords.opt-in.<name>.draft/<n>", found through the format's own query (CLAP: get_extension).
 *   3. Its names begin `optin_` or `OPTIN_`; every struct and table begins with `uint32_t size`.
 *   4. A table carries its own opaque context, passed back as the first argument of each call: no format type in a signature.
 *   5. A level never requires another: each is useful alone, and a party that knows only some levels ignores the rest.
 *
 * LEVEL 1, PARAM MOD DISPLAY: a host tells a plugin how each of its parameters is being modulated and whether the user is
 * assigning, so the plugin's own editor can draw it on its own controls: a ring for the reach of the host's modulation, a glow
 * while the user is picking a parameter, and a click that picks one. CLAP already carries the instantaneous offset (`param_mod`)
 * and a mapping colour (`param-indication`); neither says how FAR the modulation can move a parameter, nor that the host is
 * waiting for a pick.
 *
 * FORMATS. The table and the record are format-independent: plain data and calls on the table's own context. The id string
 * below is the CLAP binding (the host returns the table from `get_extension`); another format hands over the same table its own way.
 *
 * DRAFT. A revision that changes meaning takes a new number. A reader takes no more than the writer wrote (the `size` fields),
 * and a field past that is absent (zero), never garbage.
 *
 * THREADS. Every call is [thread-safe]: a plugin's editor commonly draws and handles input on a thread of its own (an X11
 * event loop), not the host's main thread, so a read must be legal there. The host answers from a snapshot it publishes on its
 * main thread; nothing is allocated, nothing blocks for long, nothing is called back. Never call from the audio thread.
 *
 * VALUES. Reach is an OFFSET from the parameter's base value, signed, NOT clamped, given twice: in the plugin's own value space
 * (`reach_lo`/`reach_hi`, the units its parameter declarations give; CLAP: `params.get_info`), and as FRACTIONS OF THE DECLARED RANGE
 * (`reach_lo_norm`/`reach_hi_norm`; a stepped parameter's fraction is of its full range, not of a step). A widget on a dial whose
 * position is the parameter's normalised value uses the fractions and needs no knowledge of units; one that draws in a display
 * mapping of its own maps `base + reach_lo .. base + reach_hi` through it. Either way it clamps to the range, as it clamps the value.
 *
 * CACHING. Everything but a record's LIVE VALUES (`base`, `live_offset`, `offset_left`, `offset_right`) changes only when
 * `generation` moves, and an editor may cache it by generation. The live values change with every block and never move it: an editor
 * that draws one reads it each frame.
 *
 * WITHOUT IT: while the extension is absent or `get` answers false, a plugin draws nothing beyond what it draws today.
 *
 * A CONTROL THAT IS NO PARAMETER (one a plugin declares by key, level 3) has the same record, asked for and pointed at by its key
 * (`get_control`, `assign_click_control`, `assign_drag_control`). Its values are the control's units; it never has a `base` (the
 * plugin's own value is it), and its `live_offset` stands alone. Without level 3, or on a host without those entries, they answer
 * false.
 *
 * Only plain data crosses: no string, no pointer the host keeps, no pointer the plugin must free.
 */

#ifndef OPTIN_PARAM_MOD_DISPLAY_H
#define OPTIN_PARAM_MOD_DISPLAY_H

#include "guest/opt_in.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The CLAP binding: the id a plugin passes to `clap_host.get_extension`. */
#define OPTIN_EXT_PARAM_MOD_DISPLAY "com.owletrecords.opt-in.param-mod-display.draft/4"
/* THE NUMBER BEFORE, the same table without `draws_from_base`: a host answers both, and a plugin that finds no 4 asks for this. What 4 changed: a host
 * sends values over a hand only to a plugin that has said it draws from the base, where under 3 reading the record said so. */
#define OPTIN_EXT_PARAM_MOD_DISPLAY_BEFORE "com.owletrecords.opt-in.param-mod-display.draft/3"

/* WHAT IS TRUE OF ONE PARAMETER (`optin_param_mod_display.flags`). */
/* A host control drives this parameter (`host_control` says which). */
#define OPTIN_PARAM_MOD_DISPLAY_MAPPED (1u << 0)
/* The host's modulation can move it: `reach_lo` .. `reach_hi` is not 0 .. 0. */
#define OPTIN_PARAM_MOD_DISPLAY_MODULATED (1u << 1)
/* The host is in assign mode: it waits for the user to pick a parameter (the same for every parameter). */
#define OPTIN_PARAM_MOD_DISPLAY_ASSIGNING (1u << 2)
/* Assigning, and a click on this parameter would BIND it: the one a widget marks most strongly while the host is assigning. */
#define OPTIN_PARAM_MOD_DISPLAY_ASSIGNABLE (1u << 3)
/* A STEREO MODULATION REACHES IT NOW (a control the plugin declared stereo, `declaration.h`): `offset_left` and `offset_right` say what
 * each ear is given. */
#define OPTIN_PARAM_MOD_DISPLAY_STEREO (1u << 5)

/* WHICH OF THE OPTIONAL VALUES ARE SET (`optin_param_mod_display.value_flags`). */
/* `base` holds the parameter's base value. */
#define OPTIN_PARAM_MOD_DISPLAY_HAS_BASE (1u << 0)
/* `live_offset` holds the host's modulation offset now. */
#define OPTIN_PARAM_MOD_DISPLAY_HAS_LIVE_OFFSET (1u << 1)

/* ONE PARAMETER, as the host last published it. The plugin sets `size` to `sizeof(optin_param_mod_display)` before the call; the
 * host writes at most that many bytes and sets `size` to what it wrote. */
typedef struct optin_param_mod_display {
	uint32_t size;
	uint32_t flags;
	/* The reach of the host's modulation: the lowest and highest offset it can add to the base, in the plugin's units. 0, 0 when
	 * nothing modulates it. A one-way modulation has one end at 0. */
	double reach_lo;
	double reach_hi;
	/* The same reach as signed fractions of the parameter's declared range (see VALUES). */
	double reach_lo_norm;
	double reach_hi_norm;
	/* The host control that drives it, 0-based in the host's own numbering, or -1. For a label the plugin may draw ("A01"). A host may give
	 * every parameter a control of its own, and a control nothing has taken yet mirrors the parameter and drives nothing: such a parameter
	 * is not MAPPED and has -1 here until a hand, a route or a pin takes its control, so a plugin shows a label only where this is 0 or more. */
	int32_t host_control;
	/* Which of `base` and `live_offset` are set. */
	uint32_t value_flags;
	/* A PLUGIN THAT DRAWS A CONTROL FROM `base`, and has said so (`draws_from_base`), does so under its own gesture too: the host may
	 * then go on sending base + offset as values while the hand is on it, taking the plugin's output values of the gesture as the base.
	 * So the plugin does not move its control by a value event it receives then, and puts out only what the hand sets, never a value it
	 * was sent. A plugin that has not said so is sent nothing over its hand.
	 *
	 * `live_offset` ALONE (no base) is what a host gives for a control the plugin declares (`declaration.h`): its modulation reaches the
	 * plugin as control events, which an editor does not hear, and the plugin's own value is the base.
	 *
	 * BOTH ARE ALSO SET BY HOSTS THAT MODULATE DESTRUCTIVELY (a format with no separate modulation offset, where the host moves the value
	 * itself and the plugin cannot tell base from modulated): the base value and the host's offset now, in the plugin's units. A
	 * CLAP host that modulates a parameter through its value (one not flagged modulatable) sets them too; where it modulates by
	 * `param_mod` it leaves both invalid, and the plugin uses its own values. */
	double base;
	double live_offset;
	/* WITH THE FLAG `STEREO`: what the host's modulation adds to each ear now, in the parameter's units; 0 without it. Read them afresh each
	 * time: they never move `generation` (the flag does). The reach above stays one reach for both ears. */
	double offset_left;
	double offset_right;
} optin_param_mod_display;

/* THE HOST'S COLOURS, one per role, so the plugin's marks match the host's own. `size` as for the record. */
typedef struct optin_param_mod_display_colors {
	uint32_t size;
	/* A parameter a host control drives. */
	optin_rgb8 mapped;
	/* The reach ring. */
	optin_rgb8 modulated;
	/* The assign glow (drawn strongest where a click would bind). */
	optin_rgb8 armed;
	/* The marks of the two ears of a stereo modulation (the flag `STEREO`). */
	optin_rgb8 left;
	optin_rgb8 right;
} optin_param_mod_display_colors;

/* THE HOST'S SIDE. `size` is `sizeof(optin_host_param_mod_display)` as the host was built: a plugin calls an entry only if it lies
 * within `size` and is not null. `ctx` is the host's, passed back unchanged as each call's first argument. */
typedef struct optin_host_param_mod_display {
	uint32_t size;
	void* ctx;

	/* A NUMBER THAT MOVES WHENEVER ANYTHING A PLUGIN WOULD DRAW FROM THIS EXTENSION CHANGES (a flag, a reach, a colour), and
	 * otherwise stays put: a plugin polls it each frame and re-reads only when it moved. Never 0. `base` and `live_offset` never
	 * move it (they change every block): a plugin that uses them reads them each frame.
	 * [thread-safe] */
	uint64_t (*generation)(void* ctx);

	/* PARAMETER `param_id` (the plugin's own parameter id), for a retained-mode editor that reads one when it changed. False only when
	 * the host has nothing to say about any parameter; a parameter the host does not drive answers true with flags 0 (or
	 * ASSIGNING/ASSIGNABLE while assigning).
	 * [thread-safe] */
	bool (*get)(void* ctx, uint32_t param_id, optin_param_mod_display* out);

	/* `n` PARAMETERS AT ONCE, from one snapshot (an immediate-mode editor reads every dial each frame): `out[i]` for `ids[i]`, each
	 * with its own `size` set by the plugin, as for `get`. False as for `get`.
	 * [thread-safe] */
	bool (*get_many)(void* ctx, const uint32_t* ids, uint32_t n, optin_param_mod_display* out);

	/* THE HOST'S COLOURS. False leaves `out` untouched: the plugin uses its own.
	 * [thread-safe] */
	bool (*get_colors)(void* ctx, optin_param_mod_display_colors* out);

	/* THE USER CLICKED PARAMETER `param_id` IN THE PLUGIN'S EDITOR WHILE ASSIGNING. True whenever the host is assigning: the click is
	 * the host's, and the plugin starts no value edit. On an unbound parameter it is the pick (the host binds on its main thread soon,
	 * and `generation` moves); on a bound one it changes nothing. False: the host is not assigning,
	 * nothing happened, and the plugin handles the click as it always would.
	 * [thread-safe] */
	bool (*assign_click)(void* ctx, uint32_t param_id);

	/* THE USER IS DRAGGING ON PARAMETER `param_id` IN THE PLUGIN'S EDITOR: while assigning, that sets how much the host's armed source
	 * moves it, as the same drag on the host's own control would (the host makes the route if there is none). Call it with
	 * OPTIN_PMD_DRAG_BEGIN on the press, MOVE as the pointer goes and END on release; `travel` is how far the whole drag has come as a
	 * share of the parameter's range, up positive (0 on BEGIN). THE AMOUNT IS THE HOST'S, by the rules of its own control: a source that did
	 * not move the parameter yet begins at 0.4 of its range; the travel adds to that, or to the amount that stood, held within twice the
	 * range either way; a drag let go within 0.03 of nothing removes the route. True: the drag is the host's, and the plugin moves no value for it (a
	 * press taken here is not also sent to `assign_click`). False on BEGIN: handle the press as always. THE HOST SUSPENDS THE ASSIGN
	 * while its own suspend key is held (the assign flags go and this answers false), so a plugin needs no key handling of its own.
	 * [thread-safe] */
	bool (*assign_drag)(void* ctx, uint32_t param_id, uint32_t phase, double travel);

	/* THE PLUGIN'S EDITOR DRAWS PARAMETER `param_id`'s CONTROL FROM THE RECORD'S `base` wherever the record has one (see `base`): said once
	 * for each such parameter, and it stands for the instance's life. A parameter no record gives a base takes no harm from it.
	 * [thread-safe] */
	void (*draws_from_base)(void* ctx, uint32_t param_id);

	/* `get`, `assign_click` and `assign_drag` FOR THE DECLARED CONTROL `key` (terminated), a parameter or not. `get_control` answers
	 * false too for a key the host knows no control by.
	 * [thread-safe] */
	bool (*get_control)(void* ctx, const char* key, optin_param_mod_display* out);
	bool (*assign_click_control)(void* ctx, const char* key);
	bool (*assign_drag_control)(void* ctx, const char* key, uint32_t phase, double travel);
} optin_host_param_mod_display;

/* WHERE A DRAG STANDS (`assign_drag`'s `phase`). */
#define OPTIN_PMD_DRAG_BEGIN 0u
#define OPTIN_PMD_DRAG_MOVE 1u
#define OPTIN_PMD_DRAG_END 2u

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_PARAM_MOD_DISPLAY_H */
