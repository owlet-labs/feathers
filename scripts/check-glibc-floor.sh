#!/usr/bin/env bash
# Copyright © 2026 Owlet Records
# This file is part of Feathers. Feathers is free software under the GNU General Public License, version 3 or (at your option) any later version.
#
# THE GLIBC FLOOR OF A LINUX BUILD: fails if any ELF file named (or any inside a named directory) needs a GLIBC_ symbol version newer than the floor.
#   scripts/check-glibc-floor.sh <floor, e.g. 2.35> <file or directory>...
# WHY: a plugin built on a runner with a newer glibc than its users' systems does not load there ("version GLIBC_2.38 not found"). The dynamic linker refuses at
# dlopen, so no test of the plugin on the build machine can see it. This reads what the linker will be asked for, from the dynamic symbol table (objdump -T),
# and so needs no old system to run on. It considers only the versioned symbols the file imports (GLIBC_x.y[.z]; GLIBC_PRIVATE is not a version).
# The statically linked libstdc++ leaves no GLIBCXX_/CXXABI_ imports; this reports one if it ever appears, as a note, because the system's libstdc++ must then be
# new enough too.
set -euo pipefail
floor="${1:?usage: check-glibc-floor.sh <floor> <file-or-directory>...}"; shift
[ "$#" -gt 0 ] || { echo "no files named" >&2; exit 2; }
case "$floor" in [0-9]*.[0-9]*) ;; *) echo "floor must look like 2.35, not '$floor'" >&2; exit 2 ;; esac
command -v objdump >/dev/null || { echo "objdump (binutils) is needed" >&2; exit 2; }
files=()
for p in "$@"; do
	if [ -d "$p" ]; then
		while IFS= read -r -d '' f; do files+=("$f"); done < <(find "$p" -type f -print0)
	elif [ -f "$p" ]; then
		files+=("$p")
	else
		echo "missing: $p" >&2; exit 2
	fi
done
checked=0; bad=0
for f in "${files[@]}"; do
	# an ELF file, by its magic (the bundles carry resources too)
	[ "$(head -c4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
	checked=$((checked + 1))
	need="$(objdump -T "$f" 2>/dev/null | grep -E '\*UND\*' | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sort -uV | tail -n1 || true)"
	cxx="$(objdump -T "$f" 2>/dev/null | grep -E '\*UND\*' | grep -oE '(GLIBCXX|CXXABI)_[0-9]+(\.[0-9]+)+' | sort -uV | tail -n1 || true)"
	if [ -z "$need" ]; then
		printf 'ok    %-70s needs no versioned glibc symbol\n' "$f"
	else
		ver="${need#GLIBC_}"
		if [ "$(printf '%s\n%s\n' "$ver" "$floor" | sort -V | tail -n1)" = "$floor" ]; then
			printf 'ok    %-70s needs glibc %s (floor %s)\n' "$f" "$ver" "$floor"
		else
			printf 'FAIL  %-70s needs glibc %s, newer than the floor %s\n' "$f" "$ver" "$floor"
			bad=$((bad + 1))
		fi
	fi
	[ -z "$cxx" ] || printf 'note  %-70s imports %s from a shared libstdc++\n' "$f" "$cxx"
done
[ "$checked" -gt 0 ] || { echo "no ELF file among the arguments: nothing was checked, which is not a pass" >&2; exit 2; }
[ "$bad" -eq 0 ] || { echo "$bad file(s) need a newer glibc than $floor" >&2; exit 1; }
echo "all $checked ELF file(s) load on glibc $floor"
