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

# INSTALL THE FEATHERS PORTS ON WINDOWS, in one command (PowerShell):
#
#   irm https://labs.owletrecords.com/ports/install.ps1 | iex
#
# The ports are MODIFIED builds of fourteen open-source CLAP effect plugins (https://github.com/owlet-labs/feathers-ports). They are not the original authors' builds and are not
# endorsed by them. Nothing is installed until you say yes. The script finds the newest dated release, downloads the Windows zip and the release's INDEX.txt, checks both against
# SHA256SUMS.txt, unpacks into a temporary folder only, shows each plugin with its author and licence and what would be copied, and asks. On yes it copies the <Name>-feathers.clap
# files into YOUR user CLAP folder (no administrator rights) and writes a receipt, so that uninstalling removes exactly what it installed. It never runs, loads or opens anything it
# downloaded, and it does not touch the Mark of the Web (see the page https://labs.owletrecords.com/ports/ for what Windows may say about an unsigned file).
#
# A port keeps the original plugin's CLAP id, so it must not sit beside the official build of the same plugin: the standard CLAP folders are searched and a port whose id an
# official build already holds is SKIPPED (FEATHERS_PORTS_FORCE=1 installs it anyway, and then you take one of the two out).
#
# The Windows builds were built and load-checked on a CI runner and have not been run in a DAW by us. They are not code-signed, so Smart App Control, if it is on, may block them.
# To be hosted in Feathers these need a Feathers newer than v0.3.0.
#
# Options, as environment variables set before the command (a piped script takes no arguments):
#   $env:FEATHERS_PORTS_LIST = '1'       show what the newest release holds and stop (downloads and checks it, copies nothing)
#   $env:FEATHERS_PORTS_YES = '1'        copy without asking
#   $env:FEATHERS_PORTS_ONLY = 'hd26,diopser'   only these ports (folder names as the list shows them)
#   $env:FEATHERS_PORTS_UNINSTALL = '1'  remove what this script installed earlier (asks first)
#   $env:FEATHERS_PORTS_VERSION = '2026-12-10'  use that release instead of the newest
#   $env:FEATHERS_PORTS_CLAP_DIR = 'C:\some\folder'   install there instead of %LOCALAPPDATA%\Programs\Common\CLAP
#   $env:FEATHERS_PORTS_FORCE = '1'      install a port even if an official build with the same CLAP id is present
#   $env:FEATHERS_PORTS_BASE_URL = 'http://host/dir'   fetch INDEX.txt, SHA256SUMS.txt and the zip from there instead of GitHub (mirrors and tests)
# Written for Windows PowerShell 5.1, the one every Windows 10 and 11 has, and runs on PowerShell 7 too.

& {
	$ErrorActionPreference = 'Stop'
	$ProgressPreference = 'SilentlyContinue'  # 5.1's progress bar makes Invoke-WebRequest many times slower
	[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

	$repo = 'owlet-labs/feathers-ports'
	$mode = if ($env:FEATHERS_PORTS_UNINSTALL -eq '1') { 'uninstall' } elseif ($env:FEATHERS_PORTS_LIST -eq '1') { 'list' } else { 'install' }
	$assumeYes = $env:FEATHERS_PORTS_YES -eq '1'
	$force = $env:FEATHERS_PORTS_FORCE -eq '1'
	$only = @(); if ($env:FEATHERS_PORTS_ONLY) { $only = $env:FEATHERS_PORTS_ONLY -split ',' }
	$headers = @{ 'User-Agent' = 'feathers-ports-installer' }
	$clapDir = if ($env:FEATHERS_PORTS_CLAP_DIR) { $env:FEATHERS_PORTS_CLAP_DIR } else { Join-Path $env:LOCALAPPDATA 'Programs\Common\CLAP' }
	$dataDir = Join-Path $env:LOCALAPPDATA 'feathers-ports'
	$receipt = Join-Path $dataDir 'installed.txt'

	# On anything but Windows (PowerShell 7 runs elsewhere too) this is a clean stop.
	$onWindows = ($PSVersionTable.PSVersion.Major -lt 6) -or $IsWindows
	if (-not $onWindows) { Write-Host 'This installer is for Windows. On macOS and Linux use install.sh. Nothing was downloaded or changed.'; return }
	if (-not [Environment]::Is64BitOperatingSystem) { Write-Host 'The Feathers ports are built for Windows x86-64 only. Nothing was downloaded or changed.'; return }

	function Ask($question) {
		if ($assumeYes) { return $true }
		if (-not [Environment]::UserInteractive) { Write-Host 'no terminal to ask on; nothing done (set FEATHERS_PORTS_YES=1 to go ahead without asking)'; return $false }
		$a = Read-Host "$question [y/N]"
		return ($a -match '^(y|yes)$')
	}

	# ------------------------------------------------------------ uninstall: exactly what the receipt lists, and only inside the folder it names
	if ($mode -eq 'uninstall') {
		if (-not (Test-Path $receipt)) { throw "nothing to uninstall: no receipt at $receipt" }
		$lines = Get-Content -Encoding UTF8 $receipt
		$rdir = ($lines | Where-Object { $_ -like 'clap_dir=*' } | Select-Object -First 1) -replace '^clap_dir=', ''
		$items = @($lines | Where-Object { $_ -like 'item=*' } | ForEach-Object { $_ -replace '^item=', '' })
		if (-not $rdir) { throw "the receipt $receipt names no folder; refusing to guess" }
		if ($items.Count -eq 0) { throw 'the receipt lists nothing' }
		Write-Host 'This will remove, and nothing else:' -ForegroundColor Cyan
		$items | ForEach-Object { Write-Host "  $(Join-Path $rdir $_)" }
		if (-not (Ask "Remove these $($items.Count) plugins?")) { Write-Host 'nothing removed'; return }
		foreach ($i in $items) {
			if ($i -notmatch '^[A-Za-z0-9.-]+-feathers\.clap$' -or $i -match '\.\.') { Write-Host "skipping a suspicious receipt entry: $i"; continue }
			Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $rdir $i)
		}
		Remove-Item -Force $receipt
		Remove-Item -Recurse -Force -ErrorAction SilentlyContinue (Join-Path $dataDir 'docs')
		if (-not (Get-ChildItem $dataDir -ErrorAction SilentlyContinue)) { Remove-Item -Force $dataDir -ErrorAction SilentlyContinue }
		Write-Host 'Removed.' -ForegroundColor Cyan
		return
	}

	# ------------------------------------------------------------ find and fetch the release
	$base = $env:FEATHERS_PORTS_BASE_URL
	if ($base) {
		$base = $base.TrimEnd('/')
		$tag = "(from $base)"
		$sumsUrl = "$base/SHA256SUMS.txt"; $indexUrl = "$base/INDEX.txt"; $zipUrl = $null
	} else {
		if ($env:FEATHERS_PORTS_VERSION) { $api = "https://api.github.com/repos/$repo/releases/tags/$($env:FEATHERS_PORTS_VERSION)" } else { $api = "https://api.github.com/repos/$repo/releases/latest" }
		$release = Invoke-RestMethod -Headers $headers $api
		if (-not $release) { throw 'release not found' }
		$tag = $release.tag_name
		$zipAsset = $release.assets | Where-Object { $_.name -like 'feathers-ports-windows-x86_64-*.zip' } | Select-Object -First 1
		$sumsAsset = $release.assets | Where-Object { $_.name -eq 'SHA256SUMS.txt' } | Select-Object -First 1
		$indexAsset = $release.assets | Where-Object { $_.name -eq 'INDEX.txt' } | Select-Object -First 1
		if (-not $zipAsset) { throw "release $tag has no Windows build" }
		if (-not $sumsAsset) { throw "release $tag has no SHA256SUMS.txt, so the download cannot be checked" }
		if (-not $indexAsset) { throw "release $tag has no INDEX.txt" }
		$zipUrl = $zipAsset.browser_download_url; $sumsUrl = $sumsAsset.browser_download_url; $indexUrl = $indexAsset.browser_download_url
	}

	$work = Join-Path ([IO.Path]::GetTempPath()) ("feathers-ports-" + [Guid]::NewGuid())
	New-Item -ItemType Directory -Path $work | Out-Null
	try {
		function Text($uri) {
			$c = (Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri $uri).Content
			if ($c -is [byte[]]) { $c = [Text.Encoding]::UTF8.GetString($c) }
			return $c
		}
		$sums = Text $sumsUrl
		if (-not $zipUrl) {
			$zl = ($sums -split "\r?\n") | Where-Object { $_ -match '\sfeathers-ports-windows-x86_64-[0-9-]+\.zip\s*$' } | Sort-Object | Select-Object -Last 1
			if (-not $zl) { throw "no Windows zip listed in $sumsUrl" }
			$zipUrl = "$base/" + ($zl -split '\s+')[1]
		}
		$zipName = $zipUrl.Substring($zipUrl.LastIndexOf('/') + 1)
		Write-Host "Feathers ports, release $tag, for Windows x86-64" -ForegroundColor Cyan
		$zip = Join-Path $work $zipName
		Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri $zipUrl -OutFile $zip
		# the index is fetched to a FILE and hashed as the bytes it is: Windows PowerShell 5.1 decodes a text response with a guessed charset, which would change the bytes
		$indexFile = Join-Path $work 'INDEX.txt'
		Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri $indexUrl -OutFile $indexFile
		$index = [IO.File]::ReadAllText($indexFile, (New-Object Text.UTF8Encoding($false)))
		function Want($name) {
			$line = ($sums -split "\r?\n") | Where-Object { $_ -match ('\s' + [regex]::Escape($name) + '\s*$') } | Select-Object -First 1
			if (-not $line) { throw "SHA256SUMS.txt does not list $name" }
			return ($line -split '\s+')[0].ToLowerInvariant()
		}
		$got = (Get-FileHash -Algorithm SHA256 -Path $zip).Hash.ToLowerInvariant()
		if ((Want $zipName) -ne $got) { throw "checksum MISMATCH for $zipName (expected $(Want $zipName), got $got); nothing installed" }
		$gotIndex = (Get-FileHash -Algorithm SHA256 -Path $indexFile).Hash.ToLowerInvariant()
		if ((Want 'INDEX.txt') -ne $gotIndex) { throw 'INDEX.txt is not the one SHA256SUMS.txt lists; nothing installed' }
		Write-Host "checksum ok ($got)"

		$src = Join-Path $work 'x'
		# .NET's extractor, not Expand-Archive: in Windows PowerShell 5.1 Expand-Archive took three minutes over the ~5,800 entries of the zip (measured on a CI runner); this takes seconds
		Add-Type -AssemblyName System.IO.Compression.FileSystem
		[IO.Compression.ZipFile]::ExtractToDirectory($zip, $src)

		# ---------------------------------------------------- what the release holds: only plain folder and file names are acted on
		$ports = @()
		foreach ($d in (Get-ChildItem -Directory $src)) {
			if ($d.Name -notmatch '^[a-z0-9-]+$') { throw "refusing an odd folder name in the release: $($d.Name)" }
			$clap = Get-ChildItem -File -Path $d.FullName -Filter '*-feathers.clap' | Select-Object -First 1
			if (-not $clap) { continue }
			if ($clap.Name -notmatch '^[A-Za-z0-9.-]+$') { throw "refusing an odd file name in the release: $($clap.Name)" }
			$notice = Join-Path $d.FullName 'MODIFIED-NOTICE.txt'
			if (-not (Test-Path $notice)) { throw "$($d.Name) has no MODIFIED-NOTICE.txt; refusing" }
			$author = 'unknown'
			if ((Get-Content -Raw $notice) -match 'THIS IS A MODIFIED BUILD of .* by (.*?) \(GPL') { $author = $Matches[1] }
			$row = ($index -split "\r?\n") | Where-Object { $_ -match ('^\s+' + [regex]::Escape($clap.Name) + '\s') } | Select-Object -First 1
			if (-not $row -or $row -notmatch '\[clap id ([A-Za-z0-9._-]+)\]') { throw "$($clap.Name) has no CLAP id in INDEX.txt; refusing" }
			$cid = $Matches[1]
			$lic = ($row.Trim() -split '\s+')[1]
			if ($only.Count -gt 0 -and ($only -notcontains $d.Name)) { continue }
			$ports += [pscustomobject]@{ Folder = $d.Name; File = $clap.Name; Author = $author; Licence = $lic; ClapId = $cid }
		}
		if ($ports.Count -eq 0) { throw 'nothing in the release matches' }

		# ---------------------------------------------------- official builds with the same CLAP id: the standard CLAP folders and the folder installed into
		$prev = @()
		if (Test-Path $receipt) {
			$rl = Get-Content -Encoding UTF8 $receipt
			$prev = @($rl | Where-Object { $_ -like 'item=*' } | ForEach-Object { $_ -replace '^item=', '' })
			$r0 = ($rl | Where-Object { $_ -like 'clap_dir=*' } | Select-Object -First 1) -replace '^clap_dir=', ''
			if ($r0 -ne $clapDir) { throw "an earlier install went into $r0 (see $receipt); uninstall first, then install again" }
		}
		$search = @($clapDir, (Join-Path $env:LOCALAPPDATA 'Programs\Common\CLAP'), (Join-Path $env:CommonProgramFiles 'CLAP')) | Select-Object -Unique
		$holder = @{}
		$latin1 = [Text.Encoding]::GetEncoding(28591)
		foreach ($dir in $search) {
			if (-not (Test-Path $dir)) { continue }
			foreach ($f in (Get-ChildItem -File -Path $dir -Filter '*.clap')) {
				if ($f.Name -like '*-feathers.clap') { continue }
				$text = $latin1.GetString([IO.File]::ReadAllBytes($f.FullName))
				foreach ($p in $ports) { if (-not $holder.ContainsKey($p.ClapId) -and $text.Contains($p.ClapId)) { $holder[$p.ClapId] = $f.FullName } }
			}
		}

		Write-Host ''
		Write-Host "These are MODIFIED builds of other people's plugins: not the authors' builds, not affiliated with and not endorsed by them." -ForegroundColor Cyan
		Write-Host "A port keeps the original plugin's CLAP id and parameter ids, and in any other host it behaves as the original. Every one is GPL-3.0-or-later with no warranty, except Surge XT Effects, which is GPL-3.0-only;"
		Write-Host 'the notice, licence and source offer of each are kept with the receipt, and the source is in the release (feathers-ports-source-*.tar.gz).'
		Write-Host 'This installs the CLAP files only. A release also carries a VST3 (draft) folder for Surge XT Effects; it is not installed here, copy it by hand if you want it.'
		Write-Host ''
		'{0,-22} {1,-34} {2,-24} {3,-17} {4}' -f 'PORT', 'FILE', 'AUTHOR', 'LICENCE', 'STATUS' | Write-Host
		$plan = @()
		foreach ($p in $ports) {
			$dest = Join-Path $clapDir $p.File
			if ($holder.ContainsKey($p.ClapId) -and -not $force) { $status = "SKIPPED: the official build $($holder[$p.ClapId]) has this CLAP id" }
			elseif ($holder.ContainsKey($p.ClapId)) { $status = "copied (FORCE; $($holder[$p.ClapId]) has the same CLAP id: take one of the two out)"; $plan += $p }
			elseif ((Test-Path $dest) -and ($prev -notcontains $p.File)) {
				if ($force) { $status = "replaces $dest (FORCE)"; $plan += $p } else { $status = "SKIPPED: $dest exists and was not installed by this script (FEATHERS_PORTS_FORCE=1 replaces it)" }
			}
			else { $status = 'will be copied'; $plan += $p }
			'{0,-22} {1,-34} {2,-24} {3,-17} {4}' -f $p.Folder, $p.File, $p.Author, $p.Licence, $status | Write-Host
		}
		Write-Host ''
		Write-Host 'To be hosted in Feathers these need a Feathers NEWER than v0.3.0. Other hosts: untested here.'
		if ($mode -eq 'list') { Write-Host '(list: nothing copied)'; return }
		if ($plan.Count -eq 0) { Write-Host 'nothing to copy'; return }

		Write-Host ''
		Write-Host "It will copy $($plan.Count) plugins into ${clapDir}:" -ForegroundColor Cyan
		$plan | ForEach-Object { Write-Host "  $($_.File)" }
		Write-Host "and keep each port's notice, licence and source offer in $(Join-Path $dataDir 'docs'), with a receipt there for uninstalling."
		if (-not (Ask "Copy these $($plan.Count) plugins now?")) { Write-Host 'nothing copied'; return }

		# ---------------------------------------------------- copy, record, tell
		New-Item -ItemType Directory -Force -Path $clapDir, $dataDir | Out-Null
		$docs = Join-Path $dataDir 'docs'
		Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $docs
		New-Item -ItemType Directory -Force -Path $docs | Out-Null
		Copy-Item $indexFile (Join-Path $docs 'INDEX.txt')
		$installed = @(); $items = @()
		foreach ($p in $plan) {
			$dest = Join-Path $clapDir $p.File
			Copy-Item -Force (Join-Path (Join-Path $src $p.Folder) $p.File) "$dest.part"
			Move-Item -Force "$dest.part" $dest
			New-Item -ItemType Directory -Force -Path (Join-Path $docs $p.Folder) | Out-Null
			foreach ($n in 'LICENSE', 'MODIFIED-NOTICE.txt', 'SOURCE-OFFER.txt') {
				$s = Join-Path (Join-Path $src $p.Folder) $n
				if (Test-Path $s) { Copy-Item $s (Join-Path (Join-Path $docs $p.Folder) $n) }
			}
			$installed += $dest; $items += $p.File
		}
		$all = @($prev + $items | Sort-Object -Unique)
		$out = @('# installed by install-ports.ps1; uninstalling removes exactly the item= lines below, inside clap_dir', "release=$tag", "clap_dir=$clapDir") + ($all | ForEach-Object { "item=$_" })
		[IO.File]::WriteAllLines($receipt, $out, (New-Object Text.UTF8Encoding($false)))
		Write-Host "Installed $($installed.Count) plugins:" -ForegroundColor Cyan
		$installed | ForEach-Object { Write-Host "  $_" }
		Write-Host "Notices and licences: $docs"
		Write-Host "To remove exactly these again: set `$env:FEATHERS_PORTS_UNINSTALL='1' and run the command again."
		Write-Host 'Restart your DAW, or have it rescan its plugins.'
	} finally {
		Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $work
	}
}
