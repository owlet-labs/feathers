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

#pragma once

// INLINING ATTRIBUTES ON A LAMBDA, spelled once. GCC and clang take `__attribute__((always_inline))` / `((noinline))` after a lambda's parameter list. MSVC has no documented spelling for a lambda's call operator
// (`__forceinline` and `__declspec(noinline)` apply to declarations, and `[[msvc::...]]` is documented for statements and function declarations), so there the macros are empty and the compiler's own choice stands:
// the result is the same sound, only the inlining decision differs.

#if defined(__GNUC__) || defined(__clang__)
#define FEATHERS_LAMBDA_ALWAYS_INLINE __attribute__((always_inline))
#define FEATHERS_LAMBDA_NOINLINE __attribute__((noinline))
#else
#define FEATHERS_LAMBDA_ALWAYS_INLINE
#define FEATHERS_LAMBDA_NOINLINE
#endif

// ON A FUNCTION: written in place of `inline` (`FEATHERS_ALWAYS_INLINE float f()`), because it carries the keyword itself: GCC and clang see `[[gnu::always_inline]] inline`, MSVC `__forceinline` (which also
// implies inline, so writing both is error C4141).
#if defined(_MSC_VER) && !defined(__clang__)
#define FEATHERS_ALWAYS_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define FEATHERS_ALWAYS_INLINE [[gnu::always_inline]] inline
#else
#define FEATHERS_ALWAYS_INLINE inline
#endif
