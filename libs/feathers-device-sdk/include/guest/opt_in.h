/*
 * Copyright © 2026 Owlet Records
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the Feathers Device SDK, which is MIT-licensed (see LICENSE in the SDK's
 * root) so that devices of any licence, open or closed, may build against it. Feathers itself,
 * which vendors this SDK, is GPL-3.0-or-later.
 */

/*
 * The colour type (`optin_rgb8`) is part of level 1 and stable; the rest of this file is shared by levels 2 and 3 and is alpha: a draft that may change without notice
 * and without a fallback for plugins built against an earlier draft.
 *
 * These headers are MIT-licensed. A plugin that talks to Feathers only through CLAP and these headers is covered by the additional permission in
 * LICENSE-EXCEPTION.md at the root of the Feathers repository.
 */

/*
 * THE OPT-IN FAMILY'S SHARED PLAIN TYPES (see the rule at the top of `param_mod_display.h`): what more than one level uses, so
 * no level's header has to include another's. Plain C, no calls.
 */

#ifndef OPTIN_OPT_IN_H
#define OPTIN_OPT_IN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A COLOUR, 8 bits a channel. */
typedef struct optin_rgb8 {
	uint8_t red;
	uint8_t green;
	uint8_t blue;
	uint8_t reserved;
} optin_rgb8;

/* THE LONGEST NAME A LEVEL CARRIES, terminator included (CLAP's own name size). */
#define OPTIN_NAME_SIZE 256

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_OPT_IN_H */
