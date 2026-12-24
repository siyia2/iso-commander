#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Exercise actual sudo ownership through the existing interactive workflow.
set -eu
[ "$#" -eq 2 ] && [ "$(id -u)" -eq 0 ] || exit 2
binary=$(realpath "$1")
menu=$(realpath "$2")
. "$(dirname "$0")/../common/sandbox.sh"
export TMPDIR=/tmp
for ownership_mode in normal setgid; do
    (
        setup_sandbox
        install -m 700 -- "$binary" "$sandbox/integration"
        install -m 700 -- "$menu" "$sandbox/menu"
        export SUDO_UID=12345 SUDO_GID=23456 ISOCMD_TEST_OWNERSHIP="$ownership_mode"
        TERM=xterm timeout -k 5s 95s "$sandbox/integration" --workflow-test "$sandbox/menu"
        printf 'PASS: privileged file and directory ownership (%s)\n' "$ownership_mode"
    )
done
