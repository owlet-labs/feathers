# Guest demo

**Alpha.** The opt-in extensions this plugin adopts are drafts: they may change without notice, and a plugin built against an earlier draft gets no
fallback. Do not ship a plugin against them yet.

A small CLAP tremolo with an editor of its own, written as a third party would write it. It shows how little a plugin adds to feel native
in a host that offers the opt-in extensions (`guest/` headers): all of it is in `uptake.h`. Built with `-DGUEST_DEMO_OPT_IN=0` that file
is left out and it is a plain CLAP plugin.

It includes the CLAP headers, the standard library, its windowing system (X11 for now) and the opt-in headers, and nothing else.
SPDX-License-Identifier: MIT.
