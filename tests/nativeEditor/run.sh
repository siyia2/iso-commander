#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds and runs standalone native editor PTY tests in two locales.

set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
# Use the same compiler-provided standard library module as the application.
# Build all modules in the private directory so standalone tests do not alter
# the application's module cache. CXXFLAGS may enable sanitizers for the
# editor implementation and PTY driver; module interfaces stay uninstrumented.
cxx=${CXX:-g++}
version=$($cxx -dumpfullversion)
major=${version%%.*}
if [ "$major" -ge 16 ] 2>/dev/null; then
    module_flag=-fmodules
elif [ "$major" -ge 15 ] 2>/dev/null; then
    module_flag=-fmodules-ts
else
    echo "GCC 15 or newer with libstdc++ standard library modules is required" >&2
    exit 1
fi
cd "$tmp"
$cxx -std=c++23 "$module_flag" -Wall -Wextra ${CXXFLAGS:-} -fno-exceptions \
    -fno-sanitize=all -fsearch-include-path -x c++ -c bits/std.cc -o stdModule.o
$cxx -std=c++23 "$module_flag" -Wall -Wextra -Werror ${CXXFLAGS:-} -fno-exceptions \
    -fno-sanitize=all -x c++ -c "$root/modules/isocmd/platform/posix.cppm" -o posixModule.o
$cxx -std=c++23 "$module_flag" -Wall -Wextra -Werror ${CXXFLAGS:-} -fno-exceptions \
    -fno-sanitize=all -x c++ -c "$root/modules/isocmd/ui/cli/resizeChannel.cppm" -o resizeModule.o
$cxx -std=c++23 "$module_flag" -Wall -Wextra -Werror ${CXXFLAGS:-} -fno-exceptions \
    -fno-sanitize=all -x c++ -c "$root/modules/isocmd/input/lineEditor/lineEditor.cppm" -o editorModule.o
$cxx -std=c++23 "$module_flag" -Wall -Wextra -Werror ${CXXFLAGS:-} -fno-exceptions \
    "$root/src/input/lineEditor/lineEditor.cpp" "$root/tests/nativeEditor/driver.cpp" \
    stdModule.o editorModule.o resizeModule.o posixModule.o -lutil -o test-editor
mkdir "folder name"
ln -s "folder name" "linked folder"
touch regular.txt .hidden shared-a shared-b .shared-hidden
export HOME="$tmp"
LC_ALL=C TERM=xterm timeout -k 2s 25s ./test-editor
LC_ALL=C.UTF-8 TERM=xterm timeout -k 2s 25s ./test-editor
