#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs the converter backend regression tests in a private sandbox.

set -eu
if [ "$#" -ne 1 ]; then
    echo "Usage: $0 CONVERTER_BINARY" >&2
    exit 2
fi
binary=$(realpath "$1")
test_dir=$(realpath "$(dirname "$0")/..")
. "$test_dir/common/sandbox.sh"
setup_sandbox
timeout -k 5s 180s "$binary"
