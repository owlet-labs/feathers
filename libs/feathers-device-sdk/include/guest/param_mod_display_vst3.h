/*
 * Copyright © 2026 Owlet Records
 * SPDX-License-Identifier: MIT
 *
 * This file is part of the Feathers Device SDK, which is MIT-licensed (see LICENSE in the SDK's
 * root) so that devices of any licence, open or closed, may build against it. Feathers itself,
 * which vendors this SDK, is GPL-3.0-or-later.
 */

/*
 * DRAFT (alpha). The VST3 binding of level 1 is NOT stable: its id, its interface identifier and the shape of `IOptInTable` may change until a real
 * VST3 plugin has been verified on it, and a change of any of them is a new id (`.vst3-draft2`), never an edit of this one. The table it hands over is the
 * stable CLAP-era v1 table of `param_mod_display.h`, unchanged: this file is only the way a VST3 plugin is handed it.
 *
 * LEVEL 1 OF THE OPT-IN OVER VST3, THE PLUGIN'S SIDE, in plain C with no VST3 SDK header: a plugin asks the host context it was given at `initialize`
 * (an `FUnknown`, the same pointer for its component and its controller; an editor's `IPlugFrame` answers the same question) for one more interface,
 * `IOptInTable`, and calls `getTable` on it. The table is then used exactly as on CLAP (`param_mod_display_guest.h`'s readers and
 * `param_mod_display_draw.h`'s helpers take it).
 *
 *   - THE INTERFACE IS PLAIN VTABLE SHAPED: `queryInterface`, `addRef`, `release`, then `getTable`. The VST3 ABI is the C++ vtable ABI (a pointer to a table of
 *     function pointers, `this` first) on Linux, macOS and Windows x64/arm64; 32-bit Windows (stdcall) is not supported.
 *   - THE IID IS 16 RAW BYTES, the first 16 of the SHA-256 of the binding's id string (below), written as bytes and not through the SDK's four-integer macro,
 *     whose byte order differs between Windows and the other platforms.
 *   - LIFETIME: the host hands out a small reference-counted block, not its device. The plugin keeps the reference `optin_param_mod_display_from_vst3` took
 *     until it has finished with the table (`optin_pmd_vst3_release`); after the host has torn the instance down, every call answers "the host has nothing
 *     to say" (a quiet record), safe on any thread but the audio thread.
 *   - THREADS: ask on the main thread (`initialize`, or when the editor is made), as for `get_extension`; the table's calls are those of
 *     `param_mod_display.h`: any thread but the audio thread.
 */

#ifndef OPTIN_PARAM_MOD_DISPLAY_VST3_H
#define OPTIN_PARAM_MOD_DISPLAY_VST3_H

#include "guest/param_mod_display_guest.h"

#include <stdint.h>
#include <stddef.h>

#if defined(_WIN32) && !defined(_WIN64)
#error "the VST3 binding of the opt-in supports the C++ vtable ABI only (not 32-bit Windows' stdcall)"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* THE BINDING'S ID, the one string its interface identifier is derived from. A later binding or level takes its own string and so its own identifier. */
#define OPTIN_VST3_PARAM_MOD_DISPLAY_ID "com.owletrecords.opt-in.param-mod-display.v1.vst3-draft1"

/* THE INTERFACE IDENTIFIER, 16 raw bytes: the first 16 bytes of SHA-256(OPTIN_VST3_PARAM_MOD_DISPLAY_ID). A test derives them again from the string. */
#define OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES \
	{ 0x36, 0xff, 0xdd, 0x35, 0x54, 0x21, 0x1a, 0x63, 0x82, 0xe5, 0xe2, 0x34, 0xab, 0xe1, 0xd7, 0xc8 }

/* FUnknown, as its C++ vtable lays it out: `this` is the first argument, `iid` is a `TUID` (16 bytes), the answers are `tresult` (an int32; 0 is kResultOk) and a count. */
typedef struct optin_vst3_unknown optin_vst3_unknown;
typedef struct optin_vst3_unknown_vtbl {
	int32_t (*query_interface)(void* self, const void* iid, void** obj);
	uint32_t (*add_ref)(void* self);
	uint32_t (*release)(void* self);
} optin_vst3_unknown_vtbl;
struct optin_vst3_unknown {
	const optin_vst3_unknown_vtbl* vtbl;
};

/* IOptInTable : FUnknown, one method after the three. */
typedef struct optin_vst3_table_source optin_vst3_table_source;
typedef struct optin_vst3_table_source_vtbl {
	int32_t (*query_interface)(void* self, const void* iid, void** obj);
	uint32_t (*add_ref)(void* self);
	uint32_t (*release)(void* self);
	const optin_host_param_mod_display* (*get_table)(void* self);
} optin_vst3_table_source_vtbl;
struct optin_vst3_table_source {
	const optin_vst3_table_source_vtbl* vtbl;
};

/* THE REFERENCE A PLUGIN HOLDS WHILE IT USES THE TABLE: zero it before `optin_param_mod_display_from_vst3`, release it with `optin_pmd_vst3_release`. */
typedef struct optin_pmd_vst3_ref {
	optin_vst3_table_source* source;
} optin_pmd_vst3_ref;

/* THE VST3 BINDING: THE HOST'S TABLE, or null when the host has none (no context, a context that does not answer the interface, a host with no table, a table
 * short of what every host of this draft has). `funknown_context` is the `FUnknown*` the plugin was given (or its frame); `ref` receives the reference the host
 * block is kept alive by, and must be released with `optin_pmd_vst3_release` once the table is no longer used. Null with `ref->source` left null on any failure. */
static inline const optin_host_param_mod_display* optin_param_mod_display_from_vst3(void* funknown_context, optin_pmd_vst3_ref* ref) {
	static const uint8_t iid[16] = OPTIN_VST3_PARAM_MOD_DISPLAY_IID_BYTES;
	if (ref == NULL) {
		return NULL;
	}
	ref->source = NULL;
	optin_vst3_unknown* unknown = (optin_vst3_unknown*)funknown_context;
	if (unknown == NULL || unknown->vtbl == NULL || unknown->vtbl->query_interface == NULL) {
		return NULL;
	}
	void* obj = NULL;
	if (unknown->vtbl->query_interface(unknown, iid, &obj) != 0 || obj == NULL) {
		return NULL;
	}
	/* a successful queryInterface has added a reference */
	optin_vst3_table_source* source = (optin_vst3_table_source*)obj;
	const optin_host_param_mod_display* table = NULL;
	if (source->vtbl != NULL && source->vtbl->get_table != NULL) {
		table = optin_pmd_complete_(source->vtbl->get_table(source));
	}
	if (table == NULL) {
		if (source->vtbl != NULL && source->vtbl->release != NULL) {
			(void)source->vtbl->release(source);
		}
		return NULL;
	}
	ref->source = source;
	return table;
}

/* GIVE BACK THE REFERENCE (idempotent). The table must not be used afterwards. */
static inline void optin_pmd_vst3_release(optin_pmd_vst3_ref* ref) {
	if (ref != NULL && ref->source != NULL) {
		optin_vst3_table_source* source = ref->source;
		ref->source = NULL;
		(void)source->vtbl->release(source);
	}
}

#ifdef __cplusplus
}
#endif

#endif /* OPTIN_PARAM_MOD_DISPLAY_VST3_H */
