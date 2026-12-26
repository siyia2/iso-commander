#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Exercises real raw USB CLI writes on two verified disposable loop devices.

# Only invoked by run.sh; never accepts a user-selected disk.
set -eu
sandbox=${ISOCMD_TEST_SANDBOX:?}
[ "$(id -u)" -eq 0 ] && [ "$PWD" = "$sandbox" ] && [ "$(stat -c '%u:%a' "$sandbox")" = 0:700 ] || exit 2
app="$sandbox/isocmd-cli"
verify="$sandbox/isocmd-privileged-tests"
self="$sandbox/write-cli-tests.sh"
a=/dev/sdzzy
b=/dev/sdzzz
sys="$sandbox/write-sys-block"

verify_isolation() {
    [ "$(stat -Lc '%i' /proc/self/ns/mnt)" != "$ISOCMD_WRITE_PARENT_NS" ] || return 2
    [ "$(stat -Lc '%d:%i' /sys/block)" = "$(stat -Lc '%d:%i' "$sys")" ] || return 2
    [ -f /dev/.isocmd-write-fixture ] && [ "$(cat /dev/.isocmd-write-fixture)" = "$sandbox" ] || return 2
    [ "$(find /dev -type b | LC_ALL=C sort)" = "$(printf '%s\n' "$a" "$b")" ] || return 2
    "$verify" --verify-loop "$a" backing.img || return 2
    "$verify" --verify-loop "$b" backing2.img || return 2
}

if [ "$1" = setup ]; then
    [ "$#" -eq 4 ] || exit 2
    export ISOCMD_WRITE_PARENT_NS="$2"
    [ "$(stat -Lc '%i' /proc/self/ns/mnt)" != "$ISOCMD_WRITE_PARENT_NS" ] || exit 2
    original_a=$3 original_b=$4
    # Before hiding host /dev, check association and pin both original loops.
    [ "$original_a" != "$original_b" ] || exit 2
    for slot in a b; do
        case "$slot" in a) target=$original_a; backing="$sandbox/backing.img" ;; b) target=$original_b; backing="$sandbox/backing2.img" ;; esac
        case "$target" in /dev/loop[0-9]*) ;; *) exit 2;; esac
        [ -b "$target" ] && [ ! -L "$target" ] && [ "$(stat -c %t "$target")" = 7 ] || exit 2
        [ "$(losetup -n -O BACK-FILE -- "$target")" = "$backing" ] || exit 2
    done
    exec 8<"$original_a" 9<"$original_b"
    minor_a=$(printf '%d' "0x$(stat -c %T "$original_a")")
    minor_b=$(printf '%d' "0x$(stat -c %T "$original_b")")
    # All original block-device names disappear from /dev in this namespace.
    # Only the verified major/minor pairs are recreated; sysfs metadata is synthetic.
    mount --make-rprivate /
    mount -t tmpfs -o mode=0755,dev,nosuid,noexec tmpfs /dev
    # A private devpts instance gives verbose CLI output deterministic terminal
    # dimensions without exposing any host PTY or storage nodes.
    mkdir /dev/pts
    mount -t devpts -o newinstance,ptmxmode=0666,mode=0600,nosuid,noexec devpts /dev/pts
    ln -s pts/ptmx /dev/ptmx
    mknod -m 666 /dev/null c 1 3
    mknod -m 666 /dev/zero c 1 5
    mknod -m 666 /dev/random c 1 8
    mknod -m 666 /dev/urandom c 1 9
    mknod -m 600 "$a" b 7 "$minor_a"
    mknod -m 600 "$b" b 7 "$minor_b"
    printf '%s\n' "$sandbox" >/dev/.isocmd-write-fixture
    mkdir -p "$sys"
    for name in sdzzy sdzzz; do
        mkdir -p "$sys/$name/device"
        printf '1\n' >"$sys/$name/removable"
        printf '1234\n' >"$sys/$name/idVendor"
        printf 'Test\n' >"$sys/$name/device/model"
        printf '32768\n' >"$sys/$name/size"
        printf '0 0\n' >"$sys/$name/inflight"
    done
    mount --bind "$sys" /sys/block
    verify_isolation
    # Small distinct non-Windows optical-image fixtures. Aligned sizes keep
    # this test independent of the low-level writer's separate padding test.
    truncate -s 65536 a.iso b.iso
    printf '\001CD001' | dd of=a.iso bs=1 seek=32768 conv=notrunc status=none
    printf '\001CD001' | dd of=b.iso bs=1 seek=32768 conv=notrunc status=none
    printf 'fixture A' | dd of=a.iso bs=1 seek=4096 conv=notrunc status=none
    printf 'fixture B' | dd of=b.iso bs=1 seek=4096 conv=notrunc status=none
    printf 'not an optical image\n' > bad-write.iso
    truncate -s 17M oversized.iso
    truncate -s 16M zero.expected
    for name in a b; do
        cp "$name.iso" "$name.expected"
        truncate -s 16M "$name.expected"
    done
    # Exercise a verified write across the 4 MiB buffer boundary and a
    # partial final sector, with nonzero data at both boundaries.
    truncate -s 5242917 padded.iso
    printf '\001CD001' | dd of=padded.iso bs=1 seek=32768 conv=notrunc status=none
    printf 'cross-chunk' | dd of=padded.iso bs=1 seek=4194300 conv=notrunc status=none
    printf 'last-byte' | dd of=padded.iso bs=1 seek=5242908 conv=notrunc status=none
    cp padded.iso padded.expected
    truncate -s 16M padded.expected
    printf 'tail-marker' | dd of=padded.expected bs=1 seek=8388608 conv=notrunc status=none
    mkdir "$sandbox/write-mounted"
    # util-linux script preserves the child's exit status. Redirect application
    # stderr inside the PTY child, so only stdout is terminal-rendered.
    cat >"$sandbox/pty-cli" <<'PTY'
#!/bin/sh
set -eu
sandbox=${ISOCMD_TEST_SANDBOX:?}
printf '%s\n' "$@" >"$sandbox/pty-args"
: >"$sandbox/pty-app.stderr"
result=0
SHELL=/bin/sh script -q -e -c '
    stty rows 24 cols 120 || exit 2
    set --
    while IFS= read -r arg; do set -- "$@" "$arg"; done <"$ISOCMD_TEST_SANDBOX/pty-args"
    exec "$ISOCMD_TEST_SANDBOX/isocmd-cli" "$@" 2>"$ISOCMD_TEST_SANDBOX/pty-app.stderr"
' /dev/null || result=$?
cat "$sandbox/pty-app.stderr" >&2
exit "$result"
PTY
    chmod 700 "$sandbox/pty-cli"
    failed=0 total=0
    for scenario in capacity duplicate mounted busy invalid-image-silent invalid-image-verbose \
        single-silent broadcast-silent paired-silent partial-silent partial-verbose \
        single-verbose broadcast-verbose paired-verbose \
        verify-invalid-image-silent verify-invalid-image-verbose \
        verify-single-silent verify-broadcast-silent verify-paired-silent \
        verify-partial-silent verify-partial-verbose \
        verify-single-verbose verify-broadcast-verbose verify-paired-verbose \
        verify-padded-silent verify-padded-verbose; do
        total=$((total + 1))
        # Separate shells preserve errexit while allowing other cases to run
        # after a failed assertion.
        if bash "$self" case "$scenario"; then :; else
            failed=$((failed + 1))
            printf 'FAIL: w2usb scenario %s\n' "$scenario" >&2
        fi
    done
    printf 'w2usb CLI: %s/%s scenarios passed\n' "$((total - failed))" "$total"
    [ "$failed" -eq 0 ]
    exit
fi

[ "$#" -eq 2 ] && [ "$1" = case ] || exit 2
verify_isolation
# Reset only the two independently verified disposable devices. Compare the
# full 16 MiB, not just the source prefix, after every operation.
dd if=zero.expected of="$a" bs=1M conv=fsync status=none
dd if=zero.expected of="$b" bs=1M conv=fsync status=none
seed_padded_target() {
    # The first byte beyond the unpadded ISO must be overwritten by zero
    # padding; a marker well beyond the aligned image must be left intact.
    printf 'tail-marker' | dd of="$a" bs=1 seek=8388608 conv=notrunc,fsync status=none
    printf '\245' | dd of="$a" bs=1 seek=5242917 conv=notrunc,fsync status=none
}

scenario=$2
case "$scenario" in
    capacity) set -- "$PWD/oversized.iso" "$a" ;;
    duplicate) set -- "$PWD/a.iso" "$a" "$a" ;;
    mounted)
        mount -t tmpfs -o size=1M "$a" "$sandbox/write-mounted"
        trap 'umount "$sandbox/write-mounted"' EXIT
        grep -Fq -- "$a $sandbox/write-mounted tmpfs " /proc/mounts || exit 2
        set -- "$PWD/a.iso" "$a" ;;
    busy)
        printf '0 1\n' >"$sys/sdzzy/inflight"
        trap 'printf "0 0\n" >"$sys/sdzzy/inflight"' EXIT
        set -- --silent "$PWD/a.iso" "$a" ;;
    *)
        name=${scenario#verify-}
        case "${name%-*}" in
            invalid-image) set -- "$PWD/bad-write.iso" "$a" ;;
            single) set -- "$PWD/a.iso" "$a" ;;
            broadcast) set -- "$PWD/a.iso" "$a" "$b" ;;
            paired) set -- "$PWD/b.iso" "$PWD/a.iso" "$a" "$b" ;;
            partial) set -- "$PWD/a.iso" "$PWD/bad-write.iso" "$a" "$b" ;;
            padded)
                [[ "$scenario" == verify-padded-* ]] || exit 2
                seed_padded_target
                set -- "$PWD/padded.iso" "$a" ;;
            *) exit 2 ;;
        esac
        case "$name" in
            *-silent) set -- --silent "$@" ;;
            *-verbose) app="$sandbox/pty-cli" ;;
            *) exit 2 ;;
        esac
        if [ "$scenario" != "$name" ]; then set -- --verify "$@"; fi ;;
esac

rc=0
timeout -k 2s 30s "$app" w2usb "$@" </dev/null >cli.stdout.raw 2>cli.stderr.raw || rc=$?
# Only the shell opens verified devices. Pass read-only handles for full comparisons.
"$sandbox/isocmd-cli-tests" "$sandbox/isocmd-cli" write "$scenario" "$rc" 3<"$a" 4<"$b"
