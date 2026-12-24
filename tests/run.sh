#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs unit groups and unprivileged CLI regression cases.

set -eu
if [ "$#" -ne 2 ]; then
    echo "Usage: $0 UNIT_BINARY ISOCMD_BINARY" >&2
    exit 2
fi
unit=$(realpath "$1")
app=$(realpath "$2")
test_dir=$(realpath "$(dirname "$0")")
. "$test_dir/common/sandbox.sh"
setup_sandbox
. "$test_dir/common/cli.sh"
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


# Parser failures must occur before operation dispatch. No privileged targets.
expect_error() {
    expected_text=$1; shift
    cli_run "CLI parser: $*" 1 "$@"
    cli_has stderr 'Error:'
    cli_has stderr "$expected_text"
    cli_lacks stderr 'Warning:'
    cli_empty stdout
    cli_pass
}
for flag in --version -v; do
    cli_run "CLI version: $flag" 0 "$flag"
    cli_has stdout 'Iso Commander v'
    cli_empty stderr
    cli_pass
done
expect_error "Unknown action: 'not-an-action'." not-an-action
expect_error "Unknown action: 'not-an-action'." not-an-action dummy
expect_error "Unknown option '--invalid'." --invalid
expect_error "Option '--silent' must follow the action keyword." --silent
for action in mount umount unmount c2iso w2usb; do
    for flag in --invalid -x --; do
        expect_error "Unknown option '$flag'." "$action" "$flag"
        expect_error "Unknown option '$flag'." "$action" --silent "$flag" dummy
        expect_error "Unknown option '$flag'." "$action" dummy "$flag"
    done
done
# Parser failures remain visible even when --silent follows a negative depth.
for action in mount c2iso; do
    expect_error "Invalid depth option: '-dinvalid'." "$action" -d-1 -dinvalid --silent
    expect_error "Unknown option '--invalid'." "$action" -d-1 --invalid --silent
done
expect_error "Option '--silent' must follow the action keyword." --silent mount
expect_error "Invalid depth option: '-dinvalid'." mount -dinvalid dummy
expect_error "Invalid depth option: '-d9999999999999999999'." c2iso -d9999999999999999999 dummy
expect_error "Invalid depth option: '-d'." c2iso -d dummy
expect_error "Invalid depth option: '-d1x'." c2iso --silent -d1x dummy
expect_error "Option '--silent' must precede all paths." mount dummy --silent
expect_error "Option '-d0' must precede all paths." c2iso dummy -d0
expect_error 'ISO paths must precede device paths' w2usb /dev/isocmd-test-does-not-exist dummy.iso
expect_error "Option '--silent' must precede all paths." w2usb dummy.iso --silent
expect_error "Option '--verify' must precede all paths." w2usb dummy.iso --verify
for action in mount umount unmount c2iso; do
    expect_error "Option '--verify' is only supported by w2usb." "$action" --verify dummy
    expect_error "Option '--verify' is only supported by w2usb." "$action" --silent --verify dummy
done
# CCD remains a legacy input extension, not a selectable flag.
expect_error "Unknown option '--ccd'." --ccd c2iso
expect_error "Unknown option '--ccd'." c2iso --ccd dummy
expect_error "Unknown option '--ccd'." c2iso dummy --ccd
# Format options are exclusive to c2iso and must precede operands.
for flag in --bin --img --mdf --nrg --daa --gbi --uif --b5i --bwi --cdi --pdi; do
    expect_error "Option '$flag' must follow the action keyword." "$flag" c2iso
    expect_error "Option '$flag' must precede all paths." c2iso dummy "$flag"
    for action in mount umount unmount w2usb; do
        expect_error "Option '$flag' is only supported by c2iso." "$action" --silent "$flag" dummy
    done
done
# Depth options must be rejected before dispatch, even in silent mode.
for action in w2usb umount unmount; do
    for depth in -d1 -d0 -d-1 -dinvalid -d; do
        expect_error "Option '$depth' is only supported by mount and c2iso." "$action" "$depth" dummy
        expect_error "Option '$depth' is only supported by mount and c2iso." "$action" --silent "$depth" dummy
    done
done

# Only dispatch privileged actions here when permission checks must reject them.
if [ "$(id -u)" -ne 0 ]; then
    mkdir -p empty
    printf 'permission fixture' > expected.iso
    for mode in normal silent; do
        set --
        [ "$mode" != silent ] || set -- --silent
        cli_run "mount: $mode permission rejection" 1 mount "$@" "$PWD/empty"
        cli_has stderr 'Error: Root privileges required for mounting ISOs.'; cli_empty stdout; cli_pass
        for action in umount unmount; do
            cli_run "$action: $mode permission rejection" 1 "$action" "$@" "$PWD/empty"
            cli_has stderr 'Error: Root privileges required for unmounting ISOs.'; cli_empty stdout; cli_pass
        done
        cli_run "w2usb: $mode permission rejection" 1 w2usb "$@" "$PWD/expected.iso" /dev/isocmd-test-does-not-exist
        cli_line stderr 'Error: Root privileges required for writing ISOs to USB devices.'; cli_lacks stderr 'Validation errors:'; cli_empty stdout; cli_pass
    done
else
    printf '%s\n' 'SKIP: unprivileged CLI permission checks (root)'
fi
