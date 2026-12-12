#!/usr/bin/env bash
# Copyright 2026 Owlet Records
#
# This file is part of Feathers.
#
# Feathers is free software: you can redistribute it and/or modify it under the
# terms of the GNU General Public License as published by the Free Software
# Foundation, either version 3 of the License, or (at your option) any later
# version.
#
# This program is distributed in the hope that it will be useful, but WITHOUT ANY
# WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
# PARTICULAR PURPOSE.  See the GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along with
# this program.  If not, see <https://www.gnu.org/licenses/>.

# INSTALL THE FEATHERS PORTS (Linux x86-64 only for now), in one command:
#
#   curl -fsSL https://labs.owletrecords.com/ports/install.sh | bash
#
# The ports are MODIFIED builds of twelve open-source CLAP effect plugins (https://github.com/owlet-labs/feathers-ports). They are not the original authors' builds and are not
# endorsed by them. Nothing is installed until you say yes. The script finds the newest dated release, downloads the zip, checks it against the release's SHA256SUMS.txt, UNPACKS IT
# INTO A TEMPORARY FOLDER ONLY, shows you each plugin with its author and licence and what would be copied, and asks. On yes it copies the <Name>-feathers.clap files into YOUR user
# CLAP folder (no administrator rights, nothing outside your home folder) and writes a receipt, so that --uninstall removes exactly what it installed and nothing else. It never runs,
# loads or opens anything it downloaded.
#
# A port keeps the original plugin's CLAP id, so it must not sit beside the official build of the same plugin: the script looks in the standard CLAP folders and SKIPS a port whose
# id an official build already holds (--force installs it anyway, and then you take one of the two out).
#
# To be hosted in Feathers these need a Feathers newer than v0.3.0. macOS and Windows builds are not released; on those systems this script says so and does nothing.
#
# Options (after "bash -s --" when piped):
#   --list               show what the newest release holds and stop (downloads and checks it, copies nothing)
#   --yes                copy without asking
#   --only a,b           only these ports (folder names as --list shows them, e.g. hd26,diopser)
#   --uninstall          remove what this script installed earlier (asks first; --yes to skip)
#   --version TAG        use that release instead of the newest (e.g. 2026-12-10)
#   --clap-dir DIR       install into DIR instead of ~/.clap
#   --force              install a port even if an official build with the same CLAP id is present
#   --base-url URL       fetch SHA256SUMS.txt and the zip from URL/ instead of GitHub (mirrors and tests)
set -euo pipefail

repo="owlet-labs/feathers-ports"
version=""; only=""; mode="install"; assume_yes=0; force=0; clap_dir_opt=""; base_url=""
while [ $# -gt 0 ]; do
	case "$1" in
		--list) mode="list"; shift ;;
		--yes|-y) assume_yes=1; shift ;;
		--only) only="${2:?--only needs a comma-separated list of port folders}"; shift 2 ;;
		--uninstall) mode="uninstall"; shift ;;
		--version) version="${2:?--version needs a release tag}"; shift 2 ;;
		--clap-dir) clap_dir_opt="${2:?--clap-dir needs a folder}"; shift 2 ;;
		--force) force=1; shift ;;
		--base-url) base_url="${2:?--base-url needs a URL}"; shift 2 ;;
		-h|--help) sed -n '18,40p' "$0" 2>/dev/null || true; exit 0 ;;
		*) echo "install-ports.sh: unknown option $1" >&2; exit 2 ;;
	esac
done

say() { printf '\033[1m%s\033[0m\n' "$*"; }
die() { printf 'install-ports.sh: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "this needs '$1', which is not installed${2:+ ($2)}"; }

# ------------------------------------------------------------------ where this runs: Linux x86-64 only, and anything else is a clean stop
os="$(uname -s)"
if [ "$os" != "Linux" ] || [ "$(uname -m)" != "x86_64" ]; then
	echo "The Feathers ports are built for Linux x86-64 only so far; this is $os $(uname -m)."
	echo "macOS and Windows builds are not released yet. Nothing was downloaded or changed."
	exit 0
fi
need sha256sum
clap_dir="$HOME/.clap"
[ -n "$clap_dir_opt" ] && clap_dir="$clap_dir_opt"
data_dir="${XDG_DATA_HOME:-$HOME/.local/share}/feathers-ports"
receipt="$data_dir/installed.txt"

# A yes or no from the person at the keyboard, even when this script is piped into bash. No terminal and no --yes: no.
ask() {
	[ "$assume_yes" -eq 1 ] && return 0
	if (exec < /dev/tty) 2>/dev/null; then
		printf '%s [y/N] ' "$1" > /dev/tty
		local a=""; read -r a < /dev/tty || true
		case "$a" in y|Y|yes|YES|Yes) return 0 ;; esac
		return 1
	fi
	echo "no terminal to ask on; nothing done (add --yes to go ahead without asking)" >&2
	return 1
}

# ------------------------------------------------------------------ uninstall: exactly what the receipt lists, and only inside the folder it names
if [ "$mode" = "uninstall" ]; then
	[ -f "$receipt" ] || die "nothing to uninstall: no receipt at $receipt"
	rdir="$(sed -n 's/^clap_dir=//p' "$receipt" | head -1)"
	[ -n "$rdir" ] || die "the receipt $receipt names no folder; refusing to guess"
	items=()
	while IFS= read -r line; do
		case "$line" in item=*) items+=("${line#item=}") ;; esac
	done < "$receipt"
	[ "${#items[@]}" -gt 0 ] || die "the receipt lists nothing"
	say "This will remove, and nothing else:"
	for i in "${items[@]}"; do printf '  %s\n' "$rdir/$i"; done
	ask "Remove these ${#items[@]} plugins?" || { echo "nothing removed"; exit 0; }
	for i in "${items[@]}"; do
		case "$i" in ""|/*|*..*|*/*) echo "skipping a suspicious receipt entry: $i" >&2; continue ;; esac
		case "$i" in *-feathers.clap) ;; *) echo "skipping a receipt entry that is not a -feathers.clap: $i" >&2; continue ;; esac
		rm -f "${rdir:?}/$i"
	done
	rm -f "$receipt"
	rm -rf "${data_dir:?}/docs"
	rmdir "$data_dir" 2>/dev/null || true
	say "Removed."
	exit 0
fi

# ------------------------------------------------------------------ find and fetch the release
need curl
extract() { # zip, folder: everything except the per-crate licence trees (they stay in the release zip)
	if command -v unzip >/dev/null 2>&1; then unzip -q "$1" -x '*/licenses/*' -d "$2"
	elif command -v bsdtar >/dev/null 2>&1; then mkdir -p "$2" && bsdtar -xf "$1" -C "$2" --exclude '*/licenses/*'
	elif command -v python3 >/dev/null 2>&1; then
		python3 -I -c 'import sys,zipfile; z=zipfile.ZipFile(sys.argv[1]); z.extractall(sys.argv[2],[n for n in z.namelist() if "/licenses/" not in n])' "$1" "$2"
	else die "this needs 'unzip' to open the download (on Debian/Ubuntu: sudo apt install unzip)"; fi
}

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
if [ -n "$base_url" ]; then
	base="${base_url%/}"
	curl -fsSL -o "$work/SHA256SUMS.txt" "$base/SHA256SUMS.txt" || die "cannot fetch $base/SHA256SUMS.txt"
	zip_name="$(grep -o 'feathers-ports-linux-x86_64-[0-9-]*\.zip$' "$work/SHA256SUMS.txt" | sort | tail -1)"
	[ -n "$zip_name" ] || die "no Linux zip listed in $base/SHA256SUMS.txt"
	zip_url="$base/$zip_name"; tag="(from $base)"
else
	if [ -n "$version" ]; then api="https://api.github.com/repos/$repo/releases/tags/$version"
	else api="https://api.github.com/repos/$repo/releases/latest"; fi
	release_json="$(curl -fsSL "$api" 2>/dev/null || true)"
	[ -n "$release_json" ] || die "cannot read the release ${version:-latest} of $repo (no such release, or GitHub is not reachable)"
	tag="$(printf '%s' "$release_json" | grep -o '"tag_name": *"[^"]*"' | head -1 | sed 's/.*"\([^"]*\)"$/\1/')"
	url_of() { printf '%s' "$release_json" | grep -o '"browser_download_url": *"[^"]*"' | sed 's/.*"\([^"]*\)"$/\1/' | grep -- "$1" | head -1; }
	zip_url="$(url_of 'feathers-ports-linux-x86_64-[0-9-]*\.zip$')"
	sums_url="$(url_of 'SHA256SUMS.txt$')"
	[ -n "$zip_url" ] || die "release $tag has no Linux zip"
	[ -n "$sums_url" ] || die "release $tag has no SHA256SUMS.txt, so the download cannot be checked"
	zip_name="${zip_url##*/}"
	curl -fsSL -o "$work/SHA256SUMS.txt" "$sums_url"
fi
say "Feathers ports, release ${tag}"
if [ -t 2 ]; then curl -fL --progress-bar -o "$work/$zip_name" "$zip_url"; else curl -fsSL -o "$work/$zip_name" "$zip_url"; fi
want="$(grep -- " $zip_name\$" "$work/SHA256SUMS.txt" | head -1 | cut -d' ' -f1)"
got="$(sha256sum "$work/$zip_name" | cut -d' ' -f1)"
[ -n "$want" ] || die "SHA256SUMS.txt does not list $zip_name"
[ "$want" = "$got" ] || die "checksum MISMATCH for $zip_name (expected $want, got $got); nothing installed"
echo "checksum ok ($got)"

# Unpack into the temporary folder only. Nothing in it is run.
extract "$work/$zip_name" "$work/x"
src="$work/x"
[ -f "$src/README.txt" ] || die "the release has no README.txt; refusing"

# ------------------------------------------------------------------ read what it holds: only plain folder and file names are acted on
ports=()   # folder|file|author|licence|clapid
for d in "$src"/*/; do
	f="$(basename "$d")"
	case "$f" in *[!a-z0-9-]*|"") die "refusing an odd folder name in the release: $f" ;; esac
	clapfile=""
	for c in "$d"*-feathers.clap; do [ -e "$c" ] && clapfile="$(basename "$c")"; done
	[ -n "$clapfile" ] || continue
	case "$clapfile" in *[!A-Za-z0-9.-]*) die "refusing an odd file name in the release: $clapfile" ;; esac
	[ -f "$d/MODIFIED-NOTICE.txt" ] || die "$f has no MODIFIED-NOTICE.txt; refusing"
	author="$(sed -n 's/^THIS IS A MODIFIED BUILD of .* by \(.*\) (GPL.*/\1/p' "$d/MODIFIED-NOTICE.txt" | head -1)"
	cid="$(grep -F "$clapfile" "$src/README.txt" | sed -n 's/.*\[clap id \([^]]*\)\].*/\1/p' | head -1)"
	lic="$(grep -F "$clapfile" "$src/README.txt" | awk '{print $2}' | head -1)"
	[ -n "$cid" ] || die "$clapfile has no CLAP id in README.txt; refusing"
	case "$cid" in *[!A-Za-z0-9._-]*) die "refusing an odd CLAP id: $cid" ;; esac
	if [ -n "$only" ]; then case ",$only," in *",$f,"*) ;; *) continue ;; esac; fi
	ports+=("$f|$clapfile|${author:-unknown}|${lic:-unknown}|$cid")
done
[ "${#ports[@]}" -gt 0 ] || die "nothing in the release matches${only:+ --only $only}"

# ------------------------------------------------------------------ official builds with the same CLAP id: the standard search folders, and the folder installed into
ids="$work/ids.txt"
for p in "${ports[@]}"; do printf '%s\n' "${p##*|}"; done > "$ids"
prev=""
if [ -f "$receipt" ]; then
	prev="$(sed -n 's/^item=//p' "$receipt")"
	rdir0="$(sed -n 's/^clap_dir=//p' "$receipt" | head -1)"
	[ "$rdir0" = "$clap_dir" ] || die "an earlier install went into $rdir0 (see $receipt); run --uninstall first, then install again"
fi
search=("$clap_dir" "$HOME/.clap" /usr/lib/clap /usr/local/lib/clap)
if [ -n "${CLAP_PATH:-}" ]; then IFS=':' read -ra extra <<< "$CLAP_PATH"; search+=("${extra[@]}"); fi
declare -A holder=()   # clap id -> the file that holds it
declare -A seen=()
for dir in "${search[@]}"; do
	[ -d "$dir" ] || continue
	for f in "$dir"/*.clap; do
		[ -f "$f" ] || continue
		real="$(readlink -f "$f")"; [ -z "${seen[$real]:-}" ] || continue; seen[$real]=1
		case "$(basename "$f")" in *-feathers.clap) continue ;; esac
		while IFS= read -r hit; do
			[ -n "$hit" ] && [ -z "${holder[$hit]:-}" ] && holder[$hit]="$f"
		done < <(grep -aoFf "$ids" "$f" 2>/dev/null | sort -u)
	done
done

say ""
say "These are MODIFIED builds of other people's plugins: not the authors' builds, not affiliated with and not endorsed by them."
echo "A port keeps the original plugin's CLAP id and parameter ids, and in any other host it behaves as the original. Every one is GPL-3.0-or-later with no warranty;"
echo "the notice, licence and source offer of each are kept with the receipt, and the source is in the release (feathers-ports-source-*.tar.gz)."
echo
printf '%-22s %-34s %-24s %-17s %s\n' "PORT" "FILE" "AUTHOR" "LICENCE" "STATUS"
plan=(); skipped=()
for p in "${ports[@]}"; do
	IFS='|' read -r f clapfile author lic cid <<< "$p"
	status="will be copied"
	if [ -n "${holder[$cid]:-}" ] && [ "$force" -ne 1 ]; then
		status="SKIPPED: the official build ${holder[$cid]} has this CLAP id"
		skipped+=("$f")
	elif [ -n "${holder[$cid]:-}" ]; then
		status="copied (--force; ${holder[$cid]} has the same CLAP id: take one of the two out)"
		plan+=("$f|$clapfile")
	elif [ -e "$clap_dir/$clapfile" ] && ! printf '%s\n' "$prev" | grep -Fxq -- "$clapfile"; then
		if [ "$force" -eq 1 ]; then status="replaces $clap_dir/$clapfile (--force)"; plan+=("$f|$clapfile")
		else status="SKIPPED: $clap_dir/$clapfile exists and was not installed by this script (--force replaces it)"; skipped+=("$f"); fi
	else
		plan+=("$f|$clapfile")
	fi
	printf '%-22s %-34s %-24s %-17s %s\n' "$f" "$clapfile" "$author" "$lic" "$status"
done
echo
echo "To be hosted in Feathers these need a Feathers NEWER than v0.3.0. Other hosts: untested here."

[ "$mode" = "list" ] && { echo "(--list: nothing copied)"; exit 0; }
[ "${#plan[@]}" -gt 0 ] || { echo "nothing to copy"; exit 0; }

say ""
say "It will copy ${#plan[@]} plugins into $clap_dir:"
for p in "${plan[@]}"; do printf '  %s\n' "${p#*|}"; done
echo "and keep each port's notice, licence and source offer in $data_dir/docs, with a receipt there for --uninstall."
ask "Copy these ${#plan[@]} plugins now?" || { echo "nothing copied"; exit 0; }

# ------------------------------------------------------------------ copy, record, tell
mkdir -p "$clap_dir" "$data_dir"
new_items=(); installed=()
rm -rf "${data_dir:?}/docs"; mkdir -p "$data_dir/docs"
cp "$src/README.txt" "$data_dir/docs/README.txt"
for p in "${plan[@]}"; do
	f="${p%%|*}"; it="${p#*|}"
	cp "$src/$f/$it" "$clap_dir/$it.part" && mv -f "$clap_dir/$it.part" "$clap_dir/$it"
	mkdir -p "$data_dir/docs/$f"
	for n in LICENSE MODIFIED-NOTICE.txt SOURCE-OFFER.txt; do [ -f "$src/$f/$n" ] && cp "$src/$f/$n" "$data_dir/docs/$f/$n"; done
	new_items+=("$it"); installed+=("$clap_dir/$it")
done
{
	echo "# installed by install-ports.sh; --uninstall removes exactly the item= lines below, inside clap_dir"
	echo "release=$tag"
	echo "clap_dir=$clap_dir"
	{ printf '%s\n' "$prev"; printf '%s\n' "${new_items[@]}"; } | sed '/^$/d' | sort -u | sed 's/^/item=/'
} > "$receipt"

say "Installed ${installed[@]:+${#installed[@]}} plugins:"
printf '  %s\n' "${installed[@]}"
echo "Notices and licences: $data_dir/docs"
echo "To remove exactly these again: bash install-ports.sh --uninstall"
echo "Restart your DAW, or have it rescan its plugins."
