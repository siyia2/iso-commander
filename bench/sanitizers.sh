#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
cd "$(dirname -- "${BASH_SOURCE[0]}")/.."
if ((EUID == 0)); then echo 'Run as an ordinary user.' >&2; exit 1; fi
names=(unused ASan TSan UBSan)
failed=()
for mode in 1 2 3; do
    printf '\nRunning %s\n' "${names[mode]}"
    if ! make -k SANITIZE="$mode" test-unit test-converters test-integration; then
        failed+=("${names[mode]}")
    fi
done
if ((${#failed[@]})); then
    printf 'Failed configurations: %s\n' "${failed[*]}" >&2
    exit 1
fi
printf 'All three sanitizer configurations passed.\n'
