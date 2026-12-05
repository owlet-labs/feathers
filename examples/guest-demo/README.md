# Guest demo

**Level 1 (the host's modulation display) is stable (v1); levels 2 and 3 are alpha.** The extensions of levels 2 and 3 this plugin adopts are drafts: they may change without
notice, and a plugin built against an earlier draft gets no fallback. Do not ship a plugin against them yet.

A small CLAP tremolo with an editor of its own, written as a third party would write it. It shows how little a plugin adds to feel native
in a host that offers the opt-in extensions (`guest/` headers): all of it is in `uptake.h`. Built with `-DGUEST_DEMO_OPT_IN=0` that file
is left out and it is a plain CLAP plugin.

It includes the CLAP headers, the standard library, its windowing system (X11 on Linux, Win32 on Windows, Cocoa on macOS) and the opt-in headers, and nothing else. What the editor draws and what a hand does are in `editor_view.h`, independent of the platform; each `editor_*` file brings only a window, a canvas, the pointer events and a timer, and `uptake.h` does not know which one it is on.
SPDX-License-Identifier: MIT.
