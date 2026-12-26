#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise failure reporting without running the application.
set -eu
helper=$(realpath "$(dirname "$0")/cli.sh")
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
cat > probe.sh <<'PROBE'
set -eu
cli_test_source=tests/example.sh
. "$1"
cli_case=probe
printf 'output\n' >cli.stdout.raw
printf 'warning\n' >cli.stderr.raw
wrapper() { cli_empty stdout; }
case "$2" in
    direct) cli_fail 'direct failure' ;;
    assertion) cli_empty stdout ;;
    nested) wrapper ;;
esac
PROBE
for mode in direct assertion nested; do
    rc=0
    bash probe.sh "$helper" "$mode" >report 2>&1 || rc=$?
    [ "$rc" -eq 1 ]
    case "$mode" in
        direct) expected='tests/example.sh:9: probe: direct failure' ;;
        assertion) expected='tests/example.sh:10: probe: expected empty stdout' ;;
        nested) expected='tests/example.sh:7: probe: expected empty stdout' ;;
    esac
    grep -Fxq "FAIL: $expected" report
    grep -Fxq -- '--- stdout ---' report
    grep -Fxq -- '--- stderr ---' report
    grep -Fxq output report
    grep -Fxq warning report
    if [ "$mode" = nested ]; then grep -Fxq '  called from tests/example.sh:11' report; fi
done
# Exercise actual capture and verify that each command resets the hint.
cat > capture.sh <<'PROBE'
set -eu
. "$1"
app=/bin/true
cli_capture 'import: probe' import
[[ "$cli_implementation" == src/frontend/cli/ops/import.cpp ]]
cli_capture 'CLI parser: invalid option' import --invalid
[[ "$cli_implementation" == src/frontend/cli/automation.cpp ]]
cli_capture 'unmount: probe' unmount
cli_fail 'mapped failure'
PROBE
rc=0
bash capture.sh "$helper" >report 2>&1 || rc=$?
[ "$rc" -eq 1 ]
grep -Fxq '  Implementation: src/frontend/cli/ops/umount.cpp' report
for pair in import:import mount:mount umount:umount unmount:umount c2iso:convert w2usb:write; do
    action=${pair%:*}; file=${pair#*:}
    actual=$(bash -c '. "$1"; cli_implementation_for probe "$2"' _ "$helper" "$action")
    [ "$actual" = "src/frontend/cli/ops/$file.cpp" ]
done
printf 'PASS: CLI failure source locations and stream diagnostics\n'
