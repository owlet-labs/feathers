#!/usr/bin/env bash
# The soak battery's own check: runs tools/soak-host over the misbehaving plugins in tests/fixtures/soak_bad and asserts the verdict each one must get, and the tool's exit code.
#
# This file is part of Feathers.
# Copyright (C) 2026 Owlet Records — GPL-3.0-or-later.
#
# Usage: soak-host-check.sh <soak-host> <feathers_soak_bad.clap>

tool=$1
file=$2
failed=0

# expect <plugin id suffix> <check> <status> [timeout seconds]
expect() {
	local out line
	out=$("$tool" --timeout "${4:-40}" --plugin "test.feathers.soak.$1" --only "$2" "$file" 2>&1)
	line=$(printf '%s\n' "$out" | grep -E "^$3 +[^ ]+:test\.feathers\.soak\.$1 +$2( |\$)" | head -1)
	if [ -z "$line" ]; then
		echo "FAIL: $1 $2 should be $3, the tool said:"
		printf '%s\n' "$out" | grep -E "soak\.$1 " | head -5
		failed=1
	else
		echo "ok: $1 $2 is $3"
	fi
}

# expect_exit <expected code> <arguments...>
expect_exit() {
	local want=$1
	shift
	"$tool" "$@" "$file" >/dev/null 2>&1
	local got=$?
	if [ "$got" -ne "$want" ]; then
		echo "FAIL: soak-host $* exited $got, wanted $want"
		failed=1
	else
		echo "ok: exit $got for $*"
	fi
}

expect good params PASS
expect good process-44100-512 PASS
expect good param-sweep PASS
expect good state-roundtrip PASS
expect good teardown-active PASS
expect crash-process process-44100-512 CRASH
expect hang-process process-44100-512 HANG 8
expect nan process-44100-512 FAIL
expect param-nan param-sweep FAIL
expect endless-tail process-44100-512 FAIL
expect denormals process-44100-512 FAIL
expect state-forgets state-roundtrip NOTE
# the fixture is slow by 1.5 times the audio the check renders (about 16 s on one absolute schedule, whatever the runner's wake-up lateness); the timeout is several times that, so a slow runner cannot turn the verdict into a HANG
expect too-slow process-44100-512 FAIL 150
expect crash-destroy open CRASH

expect_exit 0 --plugin soak.good --only process-44100-512
expect_exit 0 --plugin soak.nan --only process-44100-512
expect_exit 1 --strict --plugin soak.nan --only process-44100-512
expect_exit 1 --plugin soak.crash-process --only process-44100-512
expect_exit 1 --timeout 6 --plugin soak.hang-process --only process-44100-512

exit $failed
