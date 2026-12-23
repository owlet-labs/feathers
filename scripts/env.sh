#!/usr/bin/env bash
# Local dev toolchain (host has no system cmake/ninja; g++-14 came from
# ppa:ubuntu-toolchain-r/test since jammy ships no such package).
# CI uses its own toolchains — this file is for this machine only.
#
# HOST-LOCAL SETTINGS live in an untracked `.env.local` at the repository root (gitignored), so this
# script names no machine's paths. It may set FEATHERS_TOOLCHAIN_DIR: a directory holding `cmake/bin`
# and `ninja-build/bin`, put first on PATH. Unset, the cmake and ninja already on PATH are used. A
# worktree has no copy of the untracked file, so the main checkout's is read when the worktree has none.
_feathers_root="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"
_feathers_local="$_feathers_root/.env.local"
if [ ! -f "$_feathers_local" ]; then
	_feathers_common="$(git -C "$_feathers_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)"
	[ -n "$_feathers_common" ] && _feathers_local="$(dirname "$_feathers_common")/.env.local"
fi
# shellcheck source=/dev/null
[ -f "$_feathers_local" ] && . "$_feathers_local"
# (_feathers_root and _feathers_common stay set until the ccache block below has used them, and are unset there.)
if [ -n "${FEATHERS_TOOLCHAIN_DIR:-}" ]; then
	export PATH="$FEATHERS_TOOLCHAIN_DIR/cmake/bin:$FEATHERS_TOOLCHAIN_DIR/ninja-build/bin:$PATH"
fi
# THE COMPILER NAME, per host. The Ubuntu dev container names g++-14 from a PPA (its Dockerfile installs the
# same). On macOS homebrew's gcc CANNOT parse the Apple SDK headers -- Swift-interop blocks (`^`) in
# CoreServices/Foundation that the VST3 SDK and the Objective-C++ files pull in -- so this host builds with
# the system Apple clang instead, which is what CI's macos leg uses too (it sets no CC/CXX at all).
if [ "$(uname -s)" != "Darwin" ] && command -v g++-14 >/dev/null 2>&1; then
	export CC=gcc-14 CXX=g++-14
fi
# THE RUST TOOLCHAIN for the optional example guest (cmake/ExampleGuest.cmake, -DFEATHERS_EXAMPLE_GUEST=ON). It lives under
# ~/.local, which the dev container mounts from the host, so it survives a container recreate; nothing is set when it is absent.
if [ -x "$HOME/.local/cargo/bin/cargo" ]; then
	export CARGO_HOME="$HOME/.local/cargo" RUSTUP_HOME="$HOME/.local/rustup"
	case ":$PATH:" in *":$CARGO_HOME/bin:"*) ;; *) export PATH="$CARGO_HOME/bin:$PATH" ;; esac
fi
# ccache lives in ~/.local/bin (no root on this host; a static release binary). The top-level
# CMakeLists.txt finds it on PATH and fronts the compiler with it -- a launcher, not a flag.
case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) export PATH="$HOME/.local/bin:$PATH" ;; esac
# CROSS-WORKTREE HITS NEED THIS. ccache hashes the absolute paths of the source and of every header it pulls in, so an object built under one
# worktree is a MISS under another. A base dir makes the paths relative before hashing; the base dir is THIS TREE'S OWN ROOT (not $HOME, which
# made the relative form depend on the build directory's depth below it, and so on where each worktree sits): an in-tree path then comes out the
# same in every tree, and the shared fetched sources, which sit outside every tree, stay absolute and equal.
# NOHASHDIR: the working directory is not part of the hash either (it only matters for debug info, but a -g build in another directory should hit).
if [ -z "${_feathers_common:-}" ]; then
	_feathers_common="$(git -C "$_feathers_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)"
fi
if [ -n "${_feathers_common:-}" ]; then
	_feathers_main="$(dirname "$_feathers_common")"
else
	_feathers_main="$_feathers_root"
fi
# THE CACHE LIVES IN THE MAIN CHECKOUT, one absolute path for it and every worktree, so its ccache.conf is writable from here (~/.config is
# read-only in the sandbox) and the dev container, which mounts the repository at the same path, sees the same cache.
# It is ignored by git (`/.ccache/`), so `git clean -fdx` in the main checkout DELETES it (as it deletes every build directory); plain
# `git clean -fd` keeps it. On a fresh clone the directory does not exist yet: ccache creates it on first use, empty, in the main checkout
# (never a second one in a worktree: the path is always the main checkout's), and the size cap below governs it from its first compile.
# FETCHED DEPENDENCIES: a worktree points FETCHCONTENT_SOURCE_DIR_* at the main checkout's build/_deps by absolute path, which lies outside the
# worktree and so stays absolute in the hash; the main checkout sees the same files inside its own root, and hashes them relative. Until the main
# checkout is configured with those same absolute directories too (or the shared dependencies move outside every tree), the fetched-dependency
# translation units hit across worktrees but not between main and a worktree; everything in the tree itself hits everywhere.
export CCACHE_DIR="$_feathers_main/.ccache"
export CCACHE_BASEDIR="$_feathers_root"
export CCACHE_NOHASHDIR=1
unset _feathers_root _feathers_local _feathers_common _feathers_main
# And hash the COMPILER'S CONTENT rather than its mtime: ccache keys the two modes differently, so a
# cache written under one is unreachable under the other. The Docker dev container hashes content
# (its g++-14 is a different file from the host's at the same version), and MEASURED from inside with
# the host still on mtime: 3 of 492 objects carried across the boundary, against 486 of 492 between two
# worktrees on the same side. Same mode both sides, same bytes, one cache.
export CCACHE_COMPILERCHECK=content
# THE CACHE CAP. The default 5 GiB was 100% full with a 49% hit rate on 2026-09-25: every worktree
# carries its own build, build-asan and install configs, which together far exceed 5 GiB, so a fresh
# worktree recompiled almost everything, so the limit is 25 GiB. Set here rather than
# with `ccache -M` because ~/.config is read-only in the sandbox; the variable governs cleanup on
# every compile made through this file.
# A build run WITHOUT this file fell back to 5 GiB and trimmed the shared cache (8.4 / 5.0 GiB,
# 21,832 cleanups, 54% hit rate), so CMakeLists.txt now carries these same three settings in the
# compiler launcher; the two must agree (25G here and there).
export CCACHE_MAXSIZE=25G
# BUILDS AND TESTS GIVE WAY TO THE AUDIO THREAD. Bitwig runs on this host, and on
# 2026-11-05 our builds at load ~60 inflated Feathers' real CPU per block ~4x (p50 2.2 ms quiet, 8.2 ms
# under load) and caused the live dropouts. Everything built or tested after sourcing this file runs at a
# lowered priority: CPU nice at least 10 and the LOWEST best-effort I/O class. MEASURED: the dev container
# already runs everything at nice 12, so the CPU half was in force when the dropouts happened -- nice does
# not stop cache, memory-bandwidth and SMT contention. The real lever is HOW MUCH builds at once (CLAUDE.md). Deliberately NOT nice 19 and not
# the idle I/O class (-c3):, so a build still
# outranks idle-class background work, and only yields to normal-priority work such as the DAW.
[ "$(ps -o ni= -p $$ 2>/dev/null | tr -d " ")" -lt 10 ] 2>/dev/null && renice -n $((10 - $(ps -o ni= -p $$ | tr -d " "))) -p $$ >/dev/null 2>&1 || true
ionice -c2 -n7 -p $$ >/dev/null 2>&1 || true
