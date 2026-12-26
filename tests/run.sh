#!/bin/bash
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
bash "$test_dir/common/cliDiagnostics.sh"
. "$test_dir/common/sandbox.sh"
setup_sandbox
cli_test_source=tests/run.sh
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
for action in import mount umount unmount c2iso w2usb; do
    for flag in --invalid -x --; do
        expect_error "Unknown option '$flag'." "$action" "$flag"
        expect_error "Unknown option '$flag'." "$action" --silent "$flag" dummy
        expect_error "Unknown option '$flag'." "$action" dummy "$flag"
    done
done
# Parser failures remain visible even when --silent follows a negative depth.
for action in import mount c2iso; do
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
for action in import mount umount unmount c2iso; do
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
    for action in import mount umount unmount w2usb; do
        expect_error "Option '$flag' is only supported by c2iso." "$action" --silent "$flag" dummy
    done
done
# Depth options must be rejected before dispatch, even in silent mode.
for action in w2usb umount unmount; do
    for depth in -d1 -d0 -d-1 -dinvalid -d; do
        expect_error "Option '$depth' is only supported by mount, import and c2iso." "$action" "$depth" dummy
        expect_error "Option '$depth' is only supported by mount, import and c2iso." "$action" --silent "$depth" dummy
    done
done

# The bare all keyword cannot be combined with any other operand.
for action in umount unmount; do
    message="'all' must be used as the sole unmount argument."
    expect_error "$message" "$action" all asd
    expect_error "$message" "$action" asd all
    expect_error "$message" "$action" all all
    expect_error "$message" "$action" --silent first all last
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

# Import uses its own HOME so earlier unit fixtures cannot influence the merge.
(
    import_summary() {
        cli_line stdout 'ImportISO summary:'
        cli_line stdout " Found:  $1"
        cli_line stdout " New:    $2"
        printf '\n\nImportISO summary:\n Found:  %s\n New:    %s\n\n' "$1" "$2" >expected-summary
        tail -c "$(wc -c <expected-summary)" cli.stdout | cmp expected-summary - ||
            cli_fail 'incorrect import summary spacing'
    }
    export HOME="$sandbox/import-home"
    mkdir -p "$HOME" import-work
    cd import-work
    mkdir -p images/nested empty-dir
    dbdir="$HOME/.local/share/isocmd/database"
    db="$dbdir/iso_commander_database.txt"
    expect_error 'import requires at least one path.' import --silent
    expect_error "Option '-d0' must precede all paths." import images -d0
    cli_run 'import: invalid operand reports warning and zero summary' 1 import missing.iso
    import_summary 0 0
    cmp expected-summary cli.stdout || cli_fail 'unexpected import output'
    printf "\nWarning: 'missing.iso' does not exist, skipping." >expected-warning
    cmp expected-warning cli.stderr || cli_fail 'incorrect warning spacing'
    cli_pass

    cli_run 'import: consecutive warnings and zero summary' 1 import missing.iso other.iso
    import_summary 0 0
    cmp expected-summary cli.stdout || cli_fail 'unexpected import output'
    printf "\nWarning: '%s' does not exist, skipping." missing.iso other.iso >expected-warning
    cmp expected-warning cli.stderr || cli_fail 'incorrect warning group spacing'
    cli_pass

    cli_run 'import: empty scan' 0 import empty-dir
    import_summary 0 0
    cli_empty stderr
    cli_pass

    touch 'images/one image.ISO' images/nested/two.iso images/ignore.bin extra.iso
    ln -s "$PWD/extra.iso" images/link.iso
    cli_run 'import: depth, mixed case and duplicate operands' 0 import -d0 images 'images/one image.ISO'
    import_summary 2 2
    cli_empty stderr
    printf '%s\n' "$PWD/images/link.iso" "$PWD/images/one image.ISO" >expected-db
    cmp expected-db "$db" || cli_fail 'unexpected surface scan or symlink spelling'
    cli_pass

    cli_run 'import: repeat scan' 0 import -d0 images
    import_summary 2 0
    cli_empty stderr
    cmp expected-db "$db" || cli_fail 'duplicate import'
    cli_pass

    rm 'images/one image.ISO'
    cli_run 'import: recursive silent import and explicit symlink' 0 import --silent images images/link.iso
    cli_quiet
    printf '%s\n' "$PWD/images/nested/two.iso" >>expected-db
    sort expected-db >expected-sorted
    sort "$db" >actual-sorted
    cmp expected-sorted actual-sorted || cli_fail 'incorrect merge or stale row removed'
    [ ! -e "$dbdir/iso_commander_path_database.txt" ] || cli_fail 'updated folder history'
    cli_pass

    mkdir -p limited/child/grandchild
    touch limited/child/one.iso limited/child/grandchild/two.iso
    cli_run 'import: depth restarts at an explicit descendant' 0 import -d0 limited limited/child
    import_summary 1 1
    cli_empty stderr
    cli_pass

    if [ "$(id -u)" -ne 0 ]; then
        mkdir -p restricted/blocked-a restricted/blocked-b restricted/readable
        touch restricted/readable/kept.iso
        chmod 000 restricted/blocked-a restricted/blocked-b
        cli_run 'import: one traversal diagnostic per failed root' 1 import restricted restricted/. restricted/readable
        import_summary 1 1
        cli_has stderr "Error traversing path: $PWD/restricted - "
        cli_has stderr 'Permission denied'
        [ "$(grep -n '^Error traversing path:' cli.stderr | cut -d: -f1)" = 3 ] ||
            cli_fail 'expected one blank line between scan announcement and first error'
        cli_lacks stderr 'Error scanning directory'
        [ "$(grep -c 'Error traversing path:' cli.stderr)" -eq 1 ] || cli_fail 'repeated root diagnostic'
        grep -Fxq "$PWD/restricted/readable/kept.iso" "$db" || cli_fail 'explicit descendant lost'
        cli_pass

        cli_run 'import: final traversal error reports zero summary' 1 import restricted/blocked-a
        cli_has stderr "Error traversing path: $PWD/restricted/blocked-a - "
        import_summary 0 0
        printf '\n' >expected-ending
        if tail -c 1 cli.stderr | cmp -s expected-ending -; then
            cli_fail 'unexpected trailing newline after traversal error'
        fi
        cli_pass

        cli_run 'import: separate operand warnings from scans and traversal errors' 1 import restricted/blocked-a asd
        printf "\nWarning: 'asd' does not exist, skipping.\n\nScanning directory %s (max depth: unlimited)..." \
            "$PWD/restricted/blocked-a" >expected-scan
        import_summary 0 0
        { head -n 2 cli.stderr; head -c "$(($(wc -c <cli.stdout) - $(wc -c <expected-summary)))" cli.stdout; } |
            cmp expected-scan - || cli_fail 'incorrect warning to scan spacing'
        [ "$(grep -n '^Error traversing path:' cli.stderr | cut -d: -f1)" = 5 ] ||
            cli_fail 'incorrect scan to error spacing'
        cli_pass

        cli_run 'import: silent traversal failures still return 1' 1 import --silent restricted
        cli_quiet
        cli_pass
        chmod 700 restricted/blocked-a restricted/blocked-b
    fi

    touch valid.iso
    cli_run 'import: partial import' 1 import missing.iso valid.iso images/ignore.bin
    cli_has stderr 'does not exist'
    cli_has stderr 'is not an ISO file'
    import_summary 1 1
    grep -Fxq "$PWD/valid.iso" "$db" || cli_fail 'missing valid path'
    cli_pass

    mkdir batch
    for i in $(seq 1 116); do touch "batch/$i.iso"; done
    cli_run 'import: seed alignment fixture' 0 import --silent batch
    cli_quiet
    cli_pass
    for i in $(seq 117 124); do touch "batch/$i.iso"; done
    cli_run 'import: align counts of different widths' 0 import batch
    import_summary 124 8
    cli_empty stderr
    cli_pass

    cp "$db" original-db
    bad=$(printf 'two\nlines.iso')
    touch "$bad"
    cli_run 'import: unrepresentable database row' 1 import --silent "$bad"
    cli_quiet
    cmp original-db "$db" || cli_fail 'stored a multiline path'
    cli_pass

    rm "$db"
    mkdir "$db"
    cli_run 'import: database failure remains visible' 1 import --silent valid.iso
    cli_empty stdout
    cli_has stderr 'Failed to update the ISO database.'
    cli_pass
)
