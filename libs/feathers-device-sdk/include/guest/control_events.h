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
 * LEVEL 3'S EVENTS, about a DECLARED control (`declaration.h`), parameter or not. THE HOST TELLS THE PLUGIN its base value and
 * what modulation adds to it, left and right. THE PLUGIN TELLS THE HOST what its own editor did to it: a hand taking it, the
 * values it set, the hand letting go. They travel in the same queues as a format's own events (the host's in the input queue, the
 * plugin's in the output queue), are timed within the block like them, and mean nothing to anyone who does not know them.
 *
 * THE CLAP BINDING: an event space of this name, whose id the plugin asks the host for (`clap.event-registry`). A host that has
 * no such space never sends them, and a plugin that was given none puts none out. Each struct begins with the five words a CLAP event header has, so that it travels as one:
 * `size`, `time`, `space_id`, `type`, `flags`.
 *
 * WHICH VALUE STANDS: for a declared control the host's base is the truth, sent after the plugin's own state is loaded and
 * whenever it moves; a modulation offset stands until another replaces it, and one of 0 takes it off. A declared control that is
 * also a parameter is spoken of by the host through these events and not through the format's parameter events.
 *
 * A HAND IN THE PLUGIN'S EDITOR moves that base: a host that takes such edits says so (`OPTIN_DECLARATION_HOST_EDITS`) and keeps
 * the value as its own base, which it saves, shows on its own control and lets its user undo, one step for each hand.
 *   - Put out GESTURE_BEGIN as the hand takes the control, a SET for each value it sets, and GESTURE_END as it lets go (a click is
 *     all three at once). A SET outside a gesture is a change with no hand on it: kept, and no step of its own.
 *   - Between the two the host sends the plugin NO BASE for that control, whatever else moves it; modulation offsets go on. A
 *     plugin need ask nothing for this (level 1's `draws_from_base` is about parameters whose value a host moves itself). After the
 *     end it sends the base only where it is not what the hand left.
 *   - SEND ONLY WHAT WAS SET HERE, never a value received.
 *   - NOT PROCESSING: ask the host for a flush (CLAP: `params.request_flush`), as for a parameter.
 *   - A control that is a parameter may be told by these or by the format's parameter events, one or the other.
 *   - A host without the flag keeps none of it: the plugin keeps such a value in its own state, and says that changed.
 *
 * DRAFT. A revision that changes meaning takes a new number.
 */

#ifndef OPTIN_CONTROL_EVENTS_H
#define OPTIN_CONTROL_EVENTS_H

#include "guest/declaration.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPTIN_CONTROL_EVENT_SPACE "com.owletrecords.opt-in.control-events.draft/1"

#define OPTIN_EVENT_CONTROL_VALUE 0u
#define OPTIN_EVENT_CONTROL_MOD 1u
/* The plugin's, to the host. */
#define OPTIN_EVENT_CONTROL_GESTURE_BEGIN 2u
#define OPTIN_EVENT_CONTROL_GESTURE_END 3u
#define OPTIN_EVENT_CONTROL_SET 4u

typedef struct optin_event_header {
	uint32_t size;
	uint32_t time;
	uint16_t space_id;
	uint16_t type;
	uint32_t flags;
} optin_event_header;

/* THE BASE of control `control` (its index in the declaration), in its own units. */
typedef struct optin_event_control_value {
	optin_event_header header;
	uint32_t control;
	uint32_t reserved;
	double value;
} optin_event_control_value;

/* WHAT MODULATION ADDS to it, in its own units, each ear. THE TWO ARE EQUAL for a control not declared stereo, and from a host that does not honour
 * that (`declaration.h`): a plugin with one value for both reads `left`. */
typedef struct optin_event_control_mod {
	optin_event_header header;
	uint32_t control;
	uint32_t reserved;
	double left;
	double right;
} optin_event_control_mod;

/* A HAND TAKES, OR LETS GO OF, the control the plugin declared as `key` (terminated). */
typedef struct optin_event_control_gesture {
	optin_event_header header;
	char key[OPTIN_KEY_SIZE];
} optin_event_control_gesture;

/* THE VALUE IT SETS, in the control's units (the host holds it to the range and the steps). */
typedef struct optin_event_control_set {
	optin_event_header header;
	double value;
	char key[OPTIN_KEY_SIZE];
} optin_event_control_set;

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_CONTROL_EVENTS_H */
