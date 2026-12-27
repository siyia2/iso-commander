#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# One Windows-media w2usb CLI scenario on verified disposable loop devices.
# Only invoked by run.sh, inside a fresh mount namespace.
set -eu
sandbox=${ISOCMD_TEST_SANDBOX:?}
[ "$(id -u)" -eq 0 ] && [ "$PWD" = "$sandbox" ] && [ "$(stat -c '%u:%a' "$sandbox")" = 0:700 ] || exit 2
[ "$#" -eq 4 ] || exit 2
parent_ns=$1 target_a=$2 target_b=$3 scenario=$4
[ "$(stat -Lc '%i' /proc/self/ns/mnt)" != "$parent_ns" ] || exit 2
for slot in a b; do
    case "$slot" in a) target=$target_a; backing="$sandbox/windows-backing.img" ;; b) target=$target_b; backing="$sandbox/backing2.img" ;; esac
    case "$target" in /dev/loop[0-9]*) ;; *) exit 2;; esac
    [ -b "$target" ] && [ ! -L "$target" ] && [ "$(stat -c %t "$target")" = 7 ] || exit 2
    [ "$(losetup -n -O BACK-FILE -- "$target")" = "$backing" ] || exit 2
done

name=${scenario#windows-}
case "$name" in verify-*) verify=1; name=${name#verify-} ;; *) verify=0 ;; esac
mode=${name##*-}
layout=${name%-*}
[ "$mode" = silent ] || [ "$mode" = verbose ] || exit 2
case "$layout" in fat-only|full|mixed|too-small|oversized) ;; *) exit 2;; esac

printf 'not an optical image\n' >bad-write.iso
expected=zero.expected
if [ "$layout" = too-small ] || [ "$layout" = oversized ]; then
    # A blank device cannot reveal a premature signature wipe.
    expected=undersized.expected
    rm -f -- "$expected"
    mkfs.fat -F 16 -n PRESERVE -C "$expected" 16384 >/dev/null
    printf 'preserve this data' | dd of="$expected" bs=1 seek=8388608 conv=notrunc status=none
else
    truncate -s 16M "$expected"
fi
dd if="$expected" of="$target_b" bs=1M conv=fsync status=none

# Replace /dev with private names for the two targets. The real devtmpfs stays
# reachable underneath for loop allocation and for the kernel's partition nodes.
mount --make-rprivate /
hostdev="$sandbox/windows-hostdev"
mkdir -p "$hostdev"
mount --bind /dev "$hostdev"
minor_a=$(printf '%d' "0x$(stat -c %T "$target_a")")
minor_b=$(printf '%d' "0x$(stat -c %T "$target_b")")
mount -t tmpfs -o mode=0755,dev,nosuid,noexec tmpfs /dev
mkdir /dev/pts
mount -t devpts -o newinstance,ptmxmode=0666,mode=0600,nosuid,noexec devpts /dev/pts
ln -s pts/ptmx /dev/ptmx
ln -s /proc/self/fd /dev/fd
mknod -m 666 /dev/null c 1 3
mknod -m 666 /dev/zero c 1 5
mknod -m 666 /dev/random c 1 8
mknod -m 666 /dev/urandom c 1 9
ln -s "$hostdev/loop-control" /dev/loop-control
for node in "$hostdev"/loop[0-9]*; do
    [ -b "$node" ] || continue
    ln -s "$node" "/dev/${node##*/}"
done

# Each undersized scenario uses the 16 MiB loop as its only target.
if [ "$layout" = too-small ] || [ "$layout" = oversized ]; then
    mknod -m 600 /dev/sdzzy b 7 "$minor_b"
    sectors_a=32768 partitions=$target_b
else
    mknod -m 600 /dev/sdzzy b 7 "$minor_a"
    mknod -m 600 /dev/sdzzz b 7 "$minor_b"
    sectors_a=2621440 partitions=$target_a
fi
for n in 1 2; do ln -s "$hostdev/${partitions##*/}p$n" "/dev/sdzzy$n"; done

# Synthetic removable-USB metadata for the targets; other entries stay real.
sys="$sandbox/windows-sys-block"
rm -rf -- "$sys"
mkdir "$sys"
for entry in /sys/block/*; do ln -s "$(readlink -f "$entry")" "$sys/${entry##*/}"; done
for disk in sdzzy sdzzz; do
    mkdir -p "$sys/$disk/device"
    printf '1\n' >"$sys/$disk/removable"
    printf '1234\n' >"$sys/$disk/idVendor"
    printf 'Test\n' >"$sys/$disk/device/model"
    printf '0 0\n' >"$sys/$disk/inflight"
    printf '32768\n' >"$sys/$disk/size"
done
printf '%s\n' "$sectors_a" >"$sys/sdzzy/size"
mount --bind "$sys" /sys/block

case "$layout" in full|too-small|oversized) image=full ;; *) image=fat-only ;; esac
tree="$sandbox/windows-$image-tree"
iso="$sandbox/windows-$image.iso"
if [ "$layout" = oversized ]; then
    cp -- "$iso" "$sandbox/windows-oversized.iso"
    iso="$sandbox/windows-oversized.iso"
    truncate -s 17M "$iso"
fi
set -- "$iso"
[ "$layout" != mixed ] || set -- "$@" "$sandbox/bad-write.iso"
set -- "$@" /dev/sdzzy
[ "$layout" != mixed ] || set -- "$@" /dev/sdzzz
[ "$verify" -eq 0 ] || set -- --verify "$@"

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
app="$sandbox/isocmd-cli"
if [ "$mode" = silent ]; then set -- --silent "$@"; else app="$sandbox/pty-cli"; fi

mounts_before=$(cat /proc/self/mountinfo)
rc=0
timeout -k 5s 600s "$app" w2usb "$@" </dev/null >cli.stdout.raw 2>cli.stderr.raw || rc=$?
[ "$(cat /proc/self/mountinfo)" = "$mounts_before" ] || { echo 'CLI left a mount behind' >&2; exit 1; }

# On success, compare every source file on the partition it belongs to.
if [ "$layout" = too-small ]; then
    # The ISO fits, but the fixed 1 GiB partition cannot be created on this loop.
    [ "$(stat -c %s "$iso")" -le 16777216 ] && [ "$rc" -eq 1 ] || exit 1
    result=0
    cmp -s -- "$expected" /dev/sdzzy || result=$?
    [ "$result" -eq 1 ] || { echo 'Expected signature wipe before partition failure' >&2; exit 1; }
elif [ "$layout" = oversized ]; then
    cmp -- "$expected" /dev/sdzzy || exit 1
else
    [ "$rc" -le 1 ] || { cat cli.stdout.raw cli.stderr.raw >&2; exit 1; }
    fat="$sandbox/windows-check-fat" ntfs="$sandbox/windows-check-ntfs"
    mkdir -p "$fat" "$ntfs"
    checked=0
    if mount -o ro /dev/sdzzy1 "$fat" && { [ "$image" != full ] || mount -o ro /dev/sdzzy2 "$ntfs"; }; then
        checked=1
        while IFS= read -r -d '' file; do
            relative=${file#"$tree"/}
            root=$fat other=$ntfs
            if [ "$image" = full ]; then
                case "$relative" in efi/*|boot/*|sources/boot.wim) ;; *) root=$ntfs other=$fat ;; esac
                [ ! -e "$other/$relative" ] || { echo "Wrong partition also has $relative" >&2; checked=0; }
            fi
            cmp -- "$file" "$root/$relative" || checked=0
        done < <(find "$tree" -type f -print0)
        [ -d "$fat/extras/empty-dir" ] || [ -d "$ntfs/extras/empty-dir" ] || checked=0
    fi
    ! mountpoint -q "$ntfs" || umount "$ntfs"
    ! mountpoint -q "$fat" || umount "$fat"
    [ "$checked" -eq 1 ] || { cat cli.stdout.raw cli.stderr.raw >&2; echo 'Target contents differ' >&2; exit 1; }
fi

"$sandbox/isocmd-cli-tests" "$sandbox/isocmd-cli" write "$scenario" "$rc" 3</dev/null 4<"$target_b"
