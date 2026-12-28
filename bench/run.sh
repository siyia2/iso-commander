#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C

die() { printf 'Error: %s\n' "$*" >&2; exit 1; }
usb_keys=(idle_poll mount_status usb_event ignored_event mixed_burst_64 discover_0 discover_1 discover_32 mount_snapshot_32)
render_keys=(render_progress_40 render_progress_120 render_list_long)
cli_keys=(startup import conversion_scan c2iso)
core_keys=(sort_100k filter_100k database_load database_merge crc64_512m
           threadpool windows_detection daa_decode uif_decode database_unchanged)
usage() {
    cat <<'HELP'
Usage: bash bench/run.sh [--usb-only | --cli-only | --core-only | --only NAME]
                         [--baseline DIR] [--no-build]
Compare against a second source directory or run standalone.
Use --no-build only with matching, already built release binaries.
Use --list for names. Grouped cases are named usb and rendering.
HELP
}

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
root=$(dirname -- "$here")
mode=all
build=1
roots=("$root")
while (($#)); do
    case $1 in
        --usb-only|--cli-only|--core-only)
            [[ $mode == all ]] || die 'Select only one benchmark subset.'
            mode=$1 ;;
        --only)
            [[ $mode == all && $# -ge 2 ]] || die 'Supply one benchmark name.'
            mode=single
            chosen=$2
            shift ;;
        --list) printf '%s\n' usb rendering "${cli_keys[@]}" "${core_keys[@]}"; exit 0 ;;
        --baseline)
            (($# >= 2 && ${#roots[@]} == 1)) || die 'Supply one baseline directory.'
            base=$(realpath -e -- "$2")
            [[ -d $base && $base != "$root" ]] || die 'Use a separate baseline directory.'
            roots=("$base" "$root")
            shift ;;
        --no-build) build=0 ;;
        -h|--help) usage; exit 0 ;;
        *) usage >&2; exit 2 ;;
    esac
    shift
done
((EUID != 0)) || die 'Run as an ordinary user.'
((BASH_VERSINFO[0] >= 5)) || die 'Bash 5 or newer is required.'
want_usb=0
want_render=0
cli=()
core=()
case $mode in
    all) want_usb=1; want_render=1; cli=("${cli_keys[@]}"); core=("${core_keys[@]}") ;;
    --usb-only) want_usb=1 ;;
    --cli-only) cli=("${cli_keys[@]}") ;;
    --core-only) core=("${core_keys[@]}") ;;
    single)
        if [[ $chosen == usb ]]; then want_usb=1
        elif [[ $chosen == rendering ]]; then want_render=1
        elif [[ " ${cli_keys[*]} " == *" $chosen "* && $chosen != *" "* ]]; then cli=("$chosen")
        elif [[ " ${core_keys[*]} " == *" $chosen "* && $chosen != *" "* ]]; then core=("$chosen")
        else die 'Unknown benchmark. See --list.'
        fi ;;
esac
monitor_supported() {
    local repo=$1
    [[ -f $repo/tests/integration/deviceMonitor.cpp &&
       -f $repo/src/frontend/tui/write2usb/monitor.cpp &&
       -f $repo/src/backend/write2usb/device/discovery.cpp ]] &&
        grep -q 'TEST_MONITOR_OBJ' "$repo/Makefile" &&
        grep -q 'class RefreshSchedule' "$repo/modules/isocmd/frontend/tui/write2usb/monitor.cppm" &&
        grep -q 'readMountSources' "$repo/modules/isocmd/backend/write2usb/device/discovery.cppm"
}

# Select the existing API for the checkout, including the pre-backend module layout.
core_supported() {
    local modules=$1/modules/isocmd db
    [[ -f $1/Makefile ]] && grep -q '^TEST_LIB_OBJS' "$1/Makefile" || return 1
    if [[ -f $modules/backend/config/paths.cppm ]]; then
        db=$modules/backend/database/storage.cppm
    elif [[ -f $modules/converters/api.cppm ]]; then
        db=$modules/database/ops.cppm
    else
        db=$modules/database/databaseOps.cppm
    fi
    [[ -f $db ]] || return 1
    if grep -q 'bool saveToDatabase(' "$db"; then
        db_flag=-DBENCH_LEGACY_DATABASE
    else
        grep -q 'DatabaseSaveResult saveToDatabase(' "$db" || return 1
    fi
    local name
    for name in filterFilesIndices hasWindowsInstallSignatures convertDaaToIso convertUifToIso; do
        grep -rqF --include='*.cppm' "$name(" "$modules" || return 1
    done
}

render_supported() {
    local interface=$1/modules/isocmd/frontend/util/terminal/textWidth.cppm
    [[ -f $1/Makefile && -f $interface && -f $1/src/frontend/util/terminal/textWidth.cpp ]] &&
        grep -q 'fitRowToWidth(' "$interface" &&
        grep -q 'clipToWidth(' "$interface" &&
        grep -q 'visibleWidth(' "$interface"
}

render_roots=()
usb_roots=()
core_roots=()
for repo in "${roots[@]}"; do
    targets=()
    db_flag=
    if (("${#cli[@]}")); then targets+=(all); fi
    if ((want_usb)); then
        if { ((!build)) && [[ -x $repo/build/release/bench-monitor ]]; } || monitor_supported "$repo"; then
            targets+=(benchmark-monitor)
            usb_roots+=("$repo")
        else
            printf 'SKIP usb: monitor benchmark API unavailable in %s\n' "$repo"
        fi
    fi
    if (("${#core[@]}")); then
        if { ((!build)) && [[ -x $repo/build/release/bench-core ]]; } || core_supported "$repo"; then
            targets+=(benchmark-core)
            core_roots+=("$repo")
        else
            printf 'SKIP core: unsupported backend API in %s\n' "$repo"
        fi
    fi
    render_flag=
    if ((want_render)); then
        if { ((!build)) && [[ -x $repo/build/release/bench-rendering ]]; } || render_supported "$repo"; then
            targets+=(benchmark-rendering)
            render_roots+=("$repo")
            if ((build)) && grep -q 'ClippedLine clippedPrefix(' "$repo/modules/isocmd/frontend/util/terminal/textWidth.cppm"; then
                render_flag=-DBENCH_CLIPPED_PREFIX
            fi
        else
            printf 'SKIP rendering: text width API unavailable in %s\n' "$repo"
        fi
    fi
    if ((build && ${#targets[@]})); then
        make -C "$repo" -f Makefile -f "$here/monitor.mk" FAST=0 STATIC=0 SANITIZE=0 BUILD_DIR=build \
            BENCH_DB_FLAG="$db_flag" BENCH_RENDER_FLAG="$render_flag" "${targets[@]}"
    fi
    for target in "${targets[@]}"; do
        case $target in
            all) binary=$repo/isocmd ;;
            benchmark-monitor) binary=$repo/build/release/bench-monitor ;;
            benchmark-rendering) binary=$repo/build/release/bench-rendering ;;
            benchmark-core) binary=$repo/build/release/bench-core ;;
        esac
        [[ -x $binary ]] || die "Missing $binary"
    done
done
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
work=$(realpath -- "$work")
cd "$work"
unset SUDO_UID SUDO_GID SUDO_USER
export TERM=dumb TMPDIR="$work"
export HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache" XDG_DATA_HOME="$work/data"
mkdir home config cache data
tree=$work/tree
image=$work/sample.img
output=$work/sample_img.iso
db=$HOME/.local/share/isocmd/database/iso_commander_database.txt

prepare_import() {
    local d folder
    mkdir "$tree"
    for d in {1..100}; do
        folder=$tree/$d
        mkdir "$folder"
        touch "$folder"/{1..4}.iso "$folder"/{5..400}.txt
        printf '%s\n' "$folder"/{1..4}.iso
    done > paths
    sort paths > import.expected
}

prepare_conversion() {
    local i
    printf '%s\n' "$output" > c2iso.expected
    # Mode 1 raw sectors, each carrying 2048 bytes of A.
    {
        head -c 15 /dev/zero
        printf '\001'
        head -c 2048 /dev/zero | tr '\000' A
        head -c 288 /dev/zero
    } > "$image"
    for i in {1..15}; do
        cat "$image" "$image" > next.img
        mv next.img "$image"
    done
    head -c 67108864 /dev/zero | tr '\000' A > payload
    [[ $(stat -c %s "$image") == 77070336 ]] || die 'Invalid IMG fixture.'
}

# Store all durations as integer picoseconds. Only the CLI uses a wall clock.
declare -A samples=()

record() {
    local repo=$1 key=$2 slot=$3 round=$4 elapsed=$5
    [[ $elapsed =~ ^[1-9][0-9]{0,15}$ ]] || die "Invalid timing for $key."
    if ((round == 0)); then
        supported+=("$repo")
    elif ((round >= 2)); then
        samples[$slot,$key]+="$elapsed "
    fi
}

measure_cli() {
    local repo=$1 key=$2 slot=$3 round=$4 start stop elapsed rc
    local -a args wrapper=(timeout -k 5s 90s)
    case $key in
        import) args=(import --silent "$tree") ;;
        conversion_scan) args=(c2iso --silent "$tree") ;;
        c2iso) args=(c2iso --silent "$image") ;;
        startup) args=(--version); wrapper=() ;;
    esac
    rm -rf home config cache data
    mkdir home config cache data
    start=$EPOCHREALTIME
    if "${wrapper[@]}" "$repo/isocmd" "${args[@]}" </dev/null >cli.log 2>&1; then
        stop=$EPOCHREALTIME
    else
        rc=$?
        if ((round == 0 && rc == 1)) && grep -Fq "Unknown action: '${args[0]}'" cli.log; then
            printf 'SKIP %s: unsupported action in %s\n' "$key" "$repo"
            return 0
        fi
        cat cli.log >&2
        die "$key failed in $repo (exit $rc)."
    fi
    elapsed=$(( ( ${stop/./} - ${start/./} ) * 1000000 ))
    case $key in
        startup) grep -Eiq 'iso commander v[0-9]+\.[0-9]+' cli.log || die 'Missing version output.' ;;
        conversion_scan)
            [[ ! -s $db && ! -s cli.log ]] || die 'Unexpected conversion scan output.'
            [[ -z $(find "$tree" -name '*_*.iso' -print -quit) ]] || die 'Unexpected conversion.' ;;
        import|c2iso)
            if [[ -s cli.log ]]; then cat cli.log >&2; fi
            sort "$db" > actual
            cmp "$key.expected" actual || die "$key database mismatch."
            if [[ $key == c2iso ]]; then
                cmp payload "$output" || die 'Incorrect conversion output.'
                rm "$output"
            fi ;;
    esac
    record "$repo" "$key" "$slot" "$round" "$elapsed"
}

measure_core() {
    local repo=$1 key=$2 slot=$3 round=$4 elapsed rc
    local sample=$work/core-$key
    mkdir -p "$sample"
    rm -rf -- "$sample/sample-home"
    if elapsed=$(cd "$sample" && HOME="$sample/sample-home" timeout -k 5s 180s \
            "$repo/build/release/bench-core" "$key" </dev/null); then
        record "$repo" "$key" "$slot" "$round" "$elapsed"
    else
        rc=$?
        if ((round == 0 && rc == 77)) && [[ $key == crc64_512m ]]; then
            printf 'SKIP %s: missing checksum CPU instructions in %s\n' "$key" "$repo"
            return 0
        fi
        die "$key failed in $repo (exit $rc)."
    fi
}
measure_group() {
    local repo=$1 slot=$2 round=$3 binary=$4 key value extra
    shift 4
    local -A readings=()
    timeout -k 5s 60s "$repo/build/release/$binary" > timings
    while read -r key value extra; do
        [[ $key =~ ^[a-z0-9_]+$ && $value =~ ^[1-9][0-9]{0,17}$ && -z $extra ]] || die "Malformed $binary result."
        [[ ! -v readings[$key] ]] || die "Duplicate result $key."
        readings[$key]=$value
    done < timings
    ((${#readings[@]} == $#)) || die "Wrong number of $binary results."
    for key in "$@"; do
        [[ -v readings[$key] ]] || die "Missing $key."
        if ((round >= 2)); then
            samples[$slot,$key]+="${readings[$key]} "
        fi
    done
}

collect() {
    local kind=$1 reverse=$2 measure=$3 round j slot n=${#roots[@]} first=0
    local -a supported=()
    samples=()
    if [[ $kind != usb && $kind != rendering ]]; then
        # The first warm-up doubles as a capability check for each binary.
        for repo in "${roots[@]}"; do
            "$measure" "$repo" "$kind" 0 0
        done
        roots=("${supported[@]}")
        n=${#roots[@]}
        first=1
    fi
    for ((round=first; round<18; ++round)); do
        for ((j=0; j<n; ++j)); do
            slot=$(((round + j + reverse) % n))
            if [[ $kind == usb ]]; then
                measure_group "${roots[slot]}" "$slot" "$round" bench-monitor "${usb_keys[@]}"
            elif [[ $kind == rendering ]]; then
                measure_group "${roots[slot]}" "$slot" "$round" bench-rendering "${render_keys[@]}"
            else
                "$measure" "${roots[slot]}" "$kind" "$slot" "$round"
            fi
        done
    done
}

median() {
    local -a values sorted
    read -ra values <<< "$1"
    (("${#values[@]}" == 16)) || die 'Expected 16 measured samples.'
    mapfile -t sorted < <(printf '%s\n' "${values[@]}" | sort -n)
    printf '%d' "$(((sorted[7] + sorted[8]) / 2))"
}

# Display milliseconds for CLI and backend runs and microseconds for monitor operations and rendering frames.
format_time() {
    local scaled=$((($1 + $2 / 20000) / ($2 / 10000)))
    printf '%d.%04d' "$((scaled / 10000))" "$((scaled % 10000))"
}

report() {
    local kind=$1 retry=$2 key a b delta sign unit=ms scale=1000000000
    shift 2
    flagged=()
    if [[ $kind == usb || $kind == rendering ]]; then unit=us; scale=1000000; fi
    for key in "$@"; do
        a=$(median "${samples[0,$key]}")
        printf '%-22s %12s %s' "$key" "$(format_time "$a" "$scale")" "$unit"
        if ((${#roots[@]} == 1)); then printf '\n'; continue; fi
        b=$(median "${samples[1,$key]}")
        delta=$(((b - a) * 1000 / a))
        sign=+
        if ((delta < 0)); then sign=-; delta=$((-delta)); fi
        printf ' -> %12s %s   %s%d.%d%%\n' "$(format_time "$b" "$scale")" "$unit" "$sign" "$((delta/10))" "$((delta%10))"
        if ((b * 10 > a * 11)); then
            if [[ $kind == usb && $retry == 0 ]]; then
                flagged+=("$key")
            else
                printf 'WARNING: %s exceeded the 10%% slowdown threshold.\n' "$key"
            fi
        fi
    done
}

run_group() {
    local kind=$1 original=${#roots[@]} measure=measure_cli
    case $kind in
        rendering) roots=("${render_roots[@]}") ;;
        usb) roots=("${usb_roots[@]}") ;;
        import|conversion_scan) [[ -d $tree ]] || prepare_import ;;
        c2iso) prepare_conversion ;;
        startup) ;;
        *) roots=("${core_roots[@]}"); measure=measure_core ;;
    esac
    collect "$kind" 0 "$measure"
    if ((${#roots[@]} == 0)); then return 0; fi
    if ((original == 2 && ${#roots[@]} == 1)); then
        printf '%s standalone: %s (no comparison)\n' "$kind" "${roots[0]}"
    fi
    if [[ $kind == usb ]]; then
        printf 'USB schedule passed: 60 monitored scans, 200 fallback scans per simulated minute.\n'
        report usb 0 "${usb_keys[@]}"
        if ((${#flagged[@]})); then
            printf 'Rechecking flagged USB results in reverse starting order.\n'
            collect usb 1 "$measure"
            report usb 1 "${flagged[@]}"
        fi
    elif [[ $kind == rendering ]]; then
        report rendering 0 "${render_keys[@]}"
    else
        report "$kind" 0 "$kind"
    fi
}

printf 'Candidate: %s\n' "$root"
if ((${#roots[@]} == 2)); then printf 'Baseline:  %s (left column)\n' "${roots[0]}"; fi
printf 'Median of 16 samples after 2 warm-ups per build.\n'
groups=()
if ((${#usb_roots[@]})); then groups+=(usb); fi
if ((${#render_roots[@]})); then groups+=(rendering); fi
groups+=("${cli[@]}")
if ((${#core_roots[@]})); then groups+=("${core[@]}"); fi
failed=()
for kind in "${groups[@]}"; do
    # Keep errexit active inside each group while allowing the next group to run.
    set +e
    (set -e; run_group "$kind")
    rc=$?
    set -e
    rm -rf -- "$work/core-$kind"
    case $kind in
        conversion_scan) rm -rf -- "$tree" ;;
        c2iso) rm -f -- "$image" "$output" payload ;;
    esac
    if ((rc != 0)); then failed+=("$kind"); fi
done
if ((${#failed[@]})); then
    printf 'Failed benchmarks: %s\n' "${failed[*]}" >&2
    exit 1
fi
