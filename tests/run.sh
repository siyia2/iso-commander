#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs unit groups and unprivileged CLI regression cases.

set -eu
if [ "$#" -ne 3 ]; then
    echo "Usage: $0 UNIT_BINARY ISOCMD_BINARY CLI_TEST_BINARY" >&2
    exit 2
fi
unit=$(realpath "$1")
app=$(realpath "$2")
runner=$(realpath "$3")
test_dir=$(realpath "$(dirname "$0")")
. "$test_dir/common/sandbox.sh"
setup_sandbox
timeout -k 5s 180s "$unit"
# Each case has an independent environment; no process-global mutation in C++.
ownership_case() {
    expected_uid=$1; expected_gid=$2; shift 2
    env -u SUDO_UID -u SUDO_GID "$@" timeout -k 2s 10s "$unit" --ownership-environment "$expected_uid" "$expected_gid"
}
ownership_case effective effective
ownership_case 12345 23456 SUDO_UID=12345 SUDO_GID=23456
ownership_case 0 0 SUDO_UID=0 SUDO_GID=0
ownership_case effective effective SUDO_UID=12345
ownership_case effective effective SUDO_GID=23456
ownership_case effective effective SUDO_UID=invalid SUDO_GID=23456
ownership_case effective effective SUDO_UID=123x SUDO_GID=23456
ownership_case effective effective SUDO_UID= SUDO_GID=23456
ownership_case effective effective SUDO_UID=999999999999999999999999999999999 SUDO_GID=23456
ownership_case 12345 effective SUDO_UID=12345 SUDO_GID=invalid
ownership_case 12345 effective SUDO_UID=12345 SUDO_GID=
ownership_case 12345 effective SUDO_UID=12345 SUDO_GID=23456x
ownership_case 12345 effective SUDO_UID=12345 SUDO_GID=999999999999999999999999999999999
printf 'PASS: invoking ownership environment cases\n'

"$runner" "$app" unit
