#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C
[[ $# == 1 && -d $1 ]] || exit 2
work=$(mktemp -d -- "$1/isocmd-storage.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
# 256 MiB of noncompressible data, generated outside timed sections.
dd if=/dev/urandom of="$work/source" bs=4M count=64 conv=fdatasync status=none
measure() {
    local label=$1 start end; shift
    start=$EPOCHREALTIME
    "$@"
    end=$EPOCHREALTIME
    awk -v label="$label" -v a="$start" -v b="$end" 'BEGIN {if(b<=a)exit 1; printf "%-24s %.2f MiB/s\n",label,256/(b-a)}'
}
printf '\nOptional storage throughput (256 MiB, one sample, direct I/O)\\n'
measure sequential_read dd if="$work/source" of=/dev/null bs=4M iflag=direct status=none
measure write_and_flush dd if="$work/source" of="$work/output" bs=4M oflag=direct conv=fdatasync status=none
cmp "$work/source" "$work/output"
rm "$work/output"
measure direct_copy dd if="$work/source" of="$work/output" bs=4M iflag=direct oflag=direct conv=fdatasync status=none
cmp "$work/source" "$work/output"
