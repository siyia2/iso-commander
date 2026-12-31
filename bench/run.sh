#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
export LC_ALL=C

die() { printf 'Error: %s\n' "$*" >&2; exit 1; }
usb_keys=(idle_poll mount_status usb_event ignored_event mixed_burst_64 discover_0 discover_1 discover_32 mount_snapshot_32)
render_keys=(render_progress_40 render_progress_120 render_list_long)
cli_keys=(startup import_40k conversion_scan c2iso empty_submissions render_pages_pty tab_filesystem_pty)
core_keys=(bg_import_40k bg_import_grouped
           sort_100k filename_sort_100k filter_100k verbose_sort
           database_load_10k database_merge_12k database_unchanged_10k database_cleanup_10k image_cache_merge_40k
           pending_selection print_list_10k print_list_100k import_complete_repaint tab_completion
           threadpool threadpool_resize
           windows_detection crc64_512m verify_file_16m
           b5i_decode bwi_decode cdi_decode daa_decode gbi_decode mdf_decode nrg_decode pdi_decode uif_decode
           daa_decode_mixed gbi_decode_mixed uif_decode_mixed)
usage() {
    cat <<'HELP'
Usage: bash bench/run.sh [--usb-only | --cli-only | --core-only | --only NAME]
                         [--baseline DIR] [--no-build] [--stats] [--storage DIR]
Compare against a second source directory or run standalone.
Use --no-build only with matching, already built release binaries.
Use --list for names. Grouped cases are named usb and rendering.
HELP
}

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
root=$(dirname -- "$here")
mode=all
build=1
stats=0
storage=
roots=("$root")
while (($#)); do
    case $1 in
        --usb-only|--cli-only|--core-only)
            [[ $mode == all ]] || die 'Select only one benchmark subset.'
            mode=$1 ;;
        --only)
            [[ $mode == all && $# -ge 2 ]] || die 'Supply one benchmark name.'
            mode=single
            case $2 in
                import) chosen=import_40k ;;
                database_merge) chosen=database_merge_12k ;;
                database_load) chosen=database_load_10k ;;
                database_unchanged) chosen=database_unchanged_10k ;;
                database_cleanup) chosen=database_cleanup_10k ;;
                import_complete_print|import_completion_during_print) chosen=import_complete_repaint ;;
                image_cache_merge) chosen=image_cache_merge_40k ;;
                *) chosen=$2 ;;
            esac
            shift ;;
        --list) printf '%s\n' usb rendering "${cli_keys[@]}" "${core_keys[@]}"; exit 0 ;;
        --baseline)
            (($# >= 2 && ${#roots[@]} == 1)) || die 'Supply one baseline directory.'
            base=$(realpath -e -- "$2")
            [[ -d $base && $base != "$root" ]] || die 'Use a separate baseline directory.'
            roots=("$base" "$root")
            shift ;;
        --stats) stats=1 ;;
        --storage) (($# >= 2)) || die 'Supply a storage directory.'
            storage=$(realpath -e -- "$2")
            [[ -d $storage && -w $storage ]] || die 'Storage directory must be writable.'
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

is_pty() {
    case $1 in
        empty_submissions|render_pages_pty|tab_filesystem_pty) return 0 ;;
        *) return 1 ;;
    esac
}

render_roots=()
usb_roots=()
core_roots=()
for repo in "${roots[@]}"; do
    targets=()
    db_flag=
    if ((${#cli[@]})); then
        for key in "${cli[@]}"; do
            if is_pty "$key"; then
                if grep -q '^TEST_MENU_BIN :=' "$repo/Makefile"; then
                    [[ " ${targets[*]} " == *" benchmark-empty-submissions "* ]] || targets+=(benchmark-empty-submissions)
                fi
            elif [[ " ${targets[*]} " != *" all "* ]]; then
                targets+=(all)
            fi
        done
    fi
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
            if grep -qs 'bool unpaginated' "$repo/modules/isocmd/frontend/tui/list/print.cppm"; then
                db_flag+=" -DBENCH_PRINT_LIST"
            fi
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
            benchmark-empty-submissions) binary=$repo/build/release/tests/isocmd-menu-test ;;
            benchmark-monitor) binary=$repo/build/release/bench-monitor ;;
            benchmark-rendering) binary=$repo/build/release/bench-rendering ;;
            benchmark-core) binary=$repo/build/release/bench-core ;;
        esac
        [[ -x $binary ]] || die "Missing $binary"
    done
done
# Keep generated fixtures local to the benchmark driver, with isolated runs.
fixture_root="$here/temp_bench_files"
[[ ! -L $fixture_root ]] || die 'temp_bench_files must not be a symbolic link.'
mkdir -p -- "$fixture_root"
work=$(mktemp -d -- "$fixture_root/run.XXXXXXXX")
group_tree=
cleanup() {
    rm -rf -- "$work"
    if [[ -n $group_tree ]]; then rm -rf -- "$group_tree"; fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
for key in "${cli[@]}"; do
    if is_pty "$key"; then
        "${CXX:-g++}" -std=c++23 -O2 -Wall -Wextra "$here/empty_submissions.cpp" -o "$work/bench-pty" -lutil || die "PTY benchmark build failed"
        break
    fi
done
work=$(realpath -- "$work")
"${CXX:-g++}" -std=c++23 -O2 -Wall -Wextra "$here/measure.cpp" -o "$work/measure"
mkdir "$work/rss"
# Record each measured process separately; grouped workloads share one process.
measured() {
    local slot=$1 key=$2 round=$3; shift 3
    local file="$work/rss-current"
    rm -f "$file"
    local rc=0
    "$work/measure" "$file" "$@" || rc=$?
    if ((rc == 0 && round >= 2)); then
        local rss
        read -r rss < "$file"
        [[ $rss =~ ^[0-9]+$ ]] || die 'Invalid RSS measurement.'
        printf '%s\t%s\t%s\n' "${roots[slot]}" "$key" "$rss" >> "$work/rss/samples"
    fi
    return "$rc"
}
cd "$work"
unset SUDO_UID SUDO_GID SUDO_USER
export TERM=dumb TMPDIR="$work"
export HOME="$work/home" XDG_CONFIG_HOME="$work/config" XDG_CACHE_HOME="$work/cache" XDG_DATA_HOME="$work/data"
mkdir home config cache data
tree=$work/tree
image=$work/sample.img
output=$work/sample_img.iso
db=$HOME/.local/share/isocmd/database/iso_commander_database.txt

# Widening a history root to three components must remain inside a private directory.
prepare_grouped() {
    local group folder
    for group in "$group_tree"/{alpha,beta}; do
        mkdir "$group"
        printf '%s;%s/1;%s/1/\n' "$group" "$group" "$group" >> grouped.history
        for folder in "$group"/{1..20}; do
            mkdir "$folder"
            touch "$folder"/{1..10}.iso "$folder"/{11..100}.txt
            printf '%s\n' "$folder"/{1..10}.iso
            # One unsaved sibling in each group requires scanning the ancestor too.
            if [[ ${folder##*/} != 20 ]]; then printf '%s\n' "$folder" >> grouped.history; fi
        done
    done > grouped.paths
    sort grouped.paths > grouped.expected
}

prepare_import() {
    local d folder
    mkdir "$tree"
    for d in {1..100}; do
        folder=$tree/$d
        mkdir "$folder"
        touch "$folder"/{1..4}.iso "$folder"/{5..400}.txt
        printf '%s\n' "$folder"/{1..4}.iso
    done > paths
    sort paths > import_40k.expected
    (( $(wc -c < import_40k.expected) <= 1048576 )) || die "Import fixture exceeds database size limit."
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
        touch "$work/supported-$slot"
    elif ((round >= 2)); then
        printf '%s\n' "$elapsed" >> "$work/sample-$slot-$key"
    fi
}

measure_cli() {
    local repo=$1 key=$2 slot=$3 round=$4 start stop elapsed rc
    local -a args wrapper=(timeout -k 5s 90s)
    if is_pty "$key"; then
        local binary=$repo/build/release/tests/isocmd-menu-test
        if [[ ! -x $binary && $round == 0 ]]; then
            printf 'SKIP %s: private terminal fixture unavailable in %s\n' "$key" "$repo"
            return 0
        fi
        rm -rf -- "$work/p"
        local -a fixture_report=(env -u BENCH_REPORT_FIXTURE)
        if ((round == 0)); then fixture_report=(env BENCH_REPORT_FIXTURE=1); fi
        elapsed=$("${fixture_report[@]}" timeout -k 5s 180s "$work/bench-pty" "$binary" "$work/p" "$key" "$work/pty-rss") || die "$key failed in $repo"
        if ((round >= 2)); then
            printf '%s\t%s\t%s\n' "$repo" "$key" "$(cat "$work/pty-rss")" >> "$work/rss/samples"
        fi
        record "$repo" "$key" "$slot" "$round" "$elapsed"
        return 0
    fi
    case $key in
        import_40k) args=(import --silent "$tree") ;;
        conversion_scan) args=(c2iso --silent "$tree") ;;
        c2iso) args=(c2iso --silent "$image") ;;
        startup) args=(--version); wrapper=() ;;
    esac
    rm -rf home config cache data
    mkdir home config cache data
    start=$EPOCHREALTIME
    if measured "$slot" "$key" "$round" "${wrapper[@]}" "$repo/isocmd" "${args[@]}" </dev/null >cli.log 2>&1; then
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
        import_40k|c2iso)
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
    local sample=$work/core-$key action=$key
    # Keep the existing driver protocol for --no-build comparisons.
    case $key in
        database_merge_12k) action=database_merge ;;
        database_load_10k) action=database_load ;;
        database_unchanged_10k) action=database_unchanged ;;
        database_cleanup_10k) action=database_cleanup ;;
        import_complete_repaint) action=import_completion_during_print ;;
        image_cache_merge_40k) action=image_cache_merge ;;
    esac
    if [[ $key == database_cleanup_10k ]]; then sample=$work/d; fi
    mkdir -p "$sample"
    rm -rf -- "$sample/sample-home"
    if elapsed=$(cd "$sample" && export HOME="$sample/sample-home" &&
            { if ((round == 0)); then export BENCH_REPORT_FIXTURE=1; else unset BENCH_REPORT_FIXTURE; fi; } && measured "$slot" "$key" "$round" timeout -k 5s 180s \
            "$repo/build/release/bench-core" "$action" </dev/null); then
        record "$repo" "$key" "$slot" "$round" "$elapsed"
    else
        rc=$?
        if ((round == 0 && rc == 77)); then
            printf 'SKIP %s: required CPU instructions or backend API unavailable in %s\n' "$key" "$repo"
            return 0
        fi
        die "$key failed in $repo (exit $rc)."
    fi
}
measure_group() {
    local repo=$1 slot=$2 round=$3 binary=$4 key value extra
    shift 4
    local -A readings=()
    measured "$slot" "$binary" "$round" timeout -k 5s 60s "$repo/build/release/$binary" > timings
    while read -r key value extra; do
        [[ $key =~ ^[a-z0-9_]+$ && $value =~ ^[1-9][0-9]{0,17}$ && -z $extra ]] || die "Malformed $binary result."
        [[ ! -v readings[$key] ]] || die "Duplicate result $key."
        readings[$key]=$value
    done < timings
    ((${#readings[@]} == $#)) || die "Wrong number of $binary results."
    for key in "$@"; do
        [[ -v readings[$key] ]] || die "Missing $key."
        if ((round >= 2)); then
            printf '%s\n' "${readings[$key]}" >> "$work/sample-$slot-$key"
        fi
    done
}

collect() {
    local kind=$1 reverse=$2 measure=$3 round j slot n=${#roots[@]} repo key rc line
    local -A inactive=()
    samples=()
    rm -f -- "$work"/sample-* "$work"/supported-*
    for ((round=0; round<18; ++round)); do
        for ((j=0; j<n; ++j)); do
            slot=$(((round + j + reverse) % n))
            [[ ! -v inactive[$slot] ]] || continue
            repo=${roots[slot]}
            set +e
            (set -e
                case $kind in
                    usb) measure_group "$repo" "$slot" "$round" bench-monitor "${usb_keys[@]}" ;;
                    rendering) measure_group "$repo" "$slot" "$round" bench-rendering "${render_keys[@]}" ;;
                    *) "$measure" "$repo" "$kind" "$slot" "$round" ;;
                esac
            ) > "$work/diagnostic" 2>&1
            rc=$?
            set -e
            if ((rc != 0)); then
                inactive[$slot]=1
                printf '%s — %s (exit %s)\n' "$kind" "$repo" "$rc" >> "$work/failures"
                while IFS= read -r line || [[ -n $line ]]; do
                    [[ $line != "Error: $kind failed in $repo (exit $rc)." ]] || continue
                    printf '%s\n' "$line" >> "$work/failures"
                done < "$work/diagnostic"
                rm -f -- "$work"/sample-"$slot"-*
                # A failed conversion may have left its output behind.
                if [[ $kind == c2iso ]]; then rm -f -- "$output"; fi
            elif ((round == 0)) && [[ $kind != usb && $kind != rendering && ! -f $work/supported-$slot ]]; then
                inactive[$slot]=1
                cat "$work/diagnostic" >> "$work/notes"
            elif [[ -s $work/diagnostic ]]; then
                cat "$work/diagnostic" >> "$work/notes"
            fi
        done
    done
    for ((slot=0; slot<n; ++slot)); do
        [[ ! -v inactive[$slot] ]] || continue
        for file in "$work"/sample-"$slot"-*; do
            [[ -f $file ]] || continue
            key=${file##*/sample-$slot-}
            samples[$slot,$key]=$(tr '\n' ' ' < "$file")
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

dispersion() {
    awk -v scale="$2" '{
        n=NF; for(i=1;i<=n;i++){v[i]=$i; sum+=$i; if(i==1||$i<lo)lo=$i; if($i>hi)hi=$i}
        mean=sum/n; for(i=1;i<=n;i++) ss+=(v[i]-mean)^2
        for(i=1;i<=n;i++)for(j=i+1;j<=n;j++)if(v[i]>v[j]){t=v[i];v[i]=v[j];v[j]=t}
        med=(v[n/2]+v[n/2+1])/2
        for(i=1;i<=n;i++)v[i]=(v[i]>med?v[i]-med:med-v[i])
        for(i=1;i<=n;i++)for(j=i+1;j<=n;j++)if(v[i]>v[j]){t=v[i];v[i]=v[j];v[j]=t}
        printf "Min %.4f  Max %.4f  MAD %.4f  CV %.2f%%",lo/scale,hi/scale,(v[n/2]+v[n/2+1])/2/scale,mean?sqrt(ss/n)/mean*100:0
    }' <<< "$1"
}
report_stats() {
    local label=$1 slot=$2 key=$3 scale=$4
    if ((stats)) && [[ -v samples[$slot,$key] ]]; then
        printf "  %-10s %s\n" "$label:" "$(dispersion "${samples[$slot,$key]}" "$scale")"
    fi
}
report() {
    local kind=$1 retry=$2 key a b delta sign unit=ms scale=1000000000 left right slot min_delta=1000000000
    shift 2
    flagged=()
    if [[ $kind == usb || $kind == rendering ]]; then unit=us; scale=1000000; min_delta=1000000; fi
    for key in "$@"; do
        left=0; right=1
        if ((${#all_roots[@]} == 2 && ${#roots[@]} == 1)) && [[ ${roots[0]} == "${all_roots[1]}" ]]; then left=1; right=0; fi
        a=; b=
        if [[ $left == 0 && -v samples[0,$key] ]]; then a=$(median "${samples[0,$key]}"); fi
        if ((${#all_roots[@]} == 2)) && [[ -v samples[$right,$key] ]]; then b=$(median "${samples[$right,$key]}"); fi
        printf '%-23s %12s %s' "$key" "$(if [[ -n $a ]]; then format_time "$a" "$scale"; else printf N/A; fi)" "$(if [[ -n $a ]]; then printf %s "$unit"; else printf '  '; fi)"
        if ((${#all_roots[@]} == 1)); then
            printf '\n'
            if [[ -n $a ]]; then report_stats Candidate 0 "$key" "$scale"; fi
            if ((stats)); then printf '\n'; fi
            continue
        fi
        if [[ -z $a || -z $b ]]; then
            printf ' -> %12s %s   N/A\n' "$(if [[ -n $b ]]; then format_time "$b" "$scale"; else printf N/A; fi)" "$(if [[ -n $b ]]; then printf %s "$unit"; else printf '  '; fi)"
            if [[ -n $a ]]; then report_stats Baseline 0 "$key" "$scale"; fi
            if [[ -n $b ]]; then report_stats Candidate "$right" "$key" "$scale"; fi
            if ((stats)); then printf '\n'; fi
            continue
        fi
        delta=$(((b - a) * 1000 / a))
        sign=+
        if ((delta < 0)); then sign=-; delta=$((-delta)); fi
        local displayed
        displayed=$(format_time "$b" "$scale")
        printf ' -> %12s %s   %-8s' "$displayed" "$unit" "$sign$((delta/10)).$((delta%10))%"
        printf '\n'
        report_stats Baseline 0 "$key" "$scale"
        report_stats Candidate "$right" "$key" "$scale"
        if ((stats)); then printf '\n'; fi
        if ((b * 10 > a * 11 && b - a > min_delta)); then
            if [[ $kind == usb && $retry == 0 ]]; then
                flagged+=("$key")
            else
                printf '%-23s %-8s (+%s %s)\n' "$key" "+$((delta/10)).$((delta%10))%" "$(format_time "$((b-a))" "$scale")" "$unit" >> "$work/regressions"
            fi
        fi
    done
}

run_group() {
    local kind=$1 original=${#roots[@]} measure=measure_cli
    case $kind in
        rendering) roots=("${render_roots[@]}") ;;
        usb) roots=("${usb_roots[@]}") ;;
        import_40k|conversion_scan) [[ -d $tree ]] || prepare_import ;;
        bg_import_40k)
            [[ -d $tree ]] || prepare_import
            roots=("${core_roots[@]}"); measure=measure_core ;;
        bg_import_grouped)
            prepare_grouped
            roots=("${core_roots[@]}"); measure=measure_core ;;
        c2iso) prepare_conversion ;;
        startup|empty_submissions|render_pages_pty|tab_filesystem_pty) ;;
        *) roots=("${core_roots[@]}"); measure=measure_core ;;
    esac
    collect "$kind" 0 "$measure"
    if ((${#roots[@]} == 0)); then return 0; fi
    if [[ $kind == usb ]]; then
        if [[ ! -s $work/failures ]]; then printf 'USB schedule passed: 60 monitored scans, 200 fallback scans per simulated minute.\n' >> "$work/notes"; fi
        report usb 0 "${usb_keys[@]}"
        if ((${#flagged[@]})); then
            printf 'Rechecking flagged USB results in reverse starting order.\n' >> "$work/notes"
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
if ((stats)); then
    printf '\nStatistics:\n'
    printf '  Min - Fastest measured sample\n'
    printf '  Max - Slowest measured sample\n'
    printf '  MAD - Median absolute deviation (typical variation from median)\n'
    printf '  CV  - Coefficient of variation (relative variability in %%)\n'
fi
# Use one separator width for all report sections, including checkout names.
performance_title=Performance
if ((${#roots[@]} == 2)); then
    performance_title='Performance (negative indicates faster execution)'
fi
report_titles=("$performance_title" 'Benchmark notes' 'Benchmark failures')
regression_title='Performance regressions (>10% and >1 us / >1 ms)'
if ((${#roots[@]} == 2)); then report_titles+=("$regression_title"); fi
for repo in "${roots[@]}"; do
    report_titles+=("Peak RSS — $(basename -- "$repo")")
done
rule_width=40
for title in "${report_titles[@]}"; do
    # Count UTF-8 characters rather than bytes under LC_ALL=C.
    chars=${title//[$'\x80'-$'\xbf']/}
    chars=${#chars}
    if ((chars > rule_width)); then rule_width=$chars; fi
done
printf -v rule '%*s' "$rule_width" ''
rule=${rule// /-}
if ((${#roots[@]} == 2)); then
    printf '\nPerformance (negative indicates faster execution)\n%s\n' "$rule"
else
    printf '\nPerformance\n%s\n' "$rule"
fi
groups=()
if ((${#usb_roots[@]})); then groups+=(usb); fi
if ((${#render_roots[@]})); then groups+=(rendering); fi
groups+=("${cli[@]}")
if ((${#core_roots[@]})); then groups+=("${core[@]}"); fi
all_roots=("${roots[@]}")
failed=()
for kind in "${groups[@]}"; do
    if [[ $kind == bg_import_grouped ]]; then
        group_tree=$(mktemp -d /tmp/isocmd-groups.XXXXXXXX)
    fi
    # Keep errexit active inside each group while allowing the next group to run.
    set +e
    (set -e; run_group "$kind") 2> "$work/group-error"
    rc=$?
    set -e
    rm -rf -- "$work/core-$kind"
    if [[ $kind == database_cleanup_10k ]]; then rm -rf -- "$work/d"; fi
    case $kind in
        conversion_scan) if [[ " ${core[*]} " != *" bg_import_40k "* ]]; then rm -rf -- "$tree"; fi ;;
        bg_import_40k) rm -rf -- "$tree" ;;
        c2iso) rm -f -- "$image" "$output" payload ;;
        bg_import_grouped) rm -rf -- "$group_tree"; group_tree= ;;
        empty_submissions|render_pages_pty|tab_filesystem_pty) rm -rf -- "$work/p" ;;
    esac
    if ((rc != 0)); then
        failed+=("$kind")
        printf '%s (exit %s)\n' "$kind" "$rc" >> "$work/failures"
        cat "$work/group-error" >> "$work/failures"
    fi
done
if [[ -n $storage ]]; then
    bash "$here/storage.sh" "$storage" || failed+=(storage)
fi
if ((${#roots[@]} == 2)); then
    printf '\n%s\n%s\n' "$regression_title" "$rule"
    if [[ -s $work/regressions ]]; then
        cat -- "$work/regressions"
    elif ((${#failed[@]})) || [[ -s $work/failures || -s $work/notes ]]; then
        printf 'None detected in completed comparisons.\n'
    else
        printf 'None detected.\n'
    fi
fi
if [[ -s $work/notes ]]; then
    printf '\nBenchmark notes\n%s\n' "$rule"
    cat "$work/notes"
fi
if [[ -s $work/failures ]]; then
    printf '\nBenchmark failures\n%s\n' "$rule"
    cat "$work/failures"
fi
if [[ -s $work/rss/samples ]]; then
    for repo in "${roots[@]}"; do
        printf '\nPeak RSS — %s\n' "$(basename -- "$repo")"
        printf '%s\n' "$rule"
        awk -F '\t' -v repo="$repo" -v rule="$rule" '
            $1 == repo {
                k=$2
                if (!(k in peak)) order[++n]=k
                if ($3>peak[k]) peak[k]=$3
            }
            END {
                for(i=1;i<=n;i++) {
                    # Select the largest remaining peak; preserve execution order on ties.
                    best=i
                    for(j=i+1;j<=n;j++)
                        if(peak[order[j]]>peak[order[best]]) best=j
                    k=order[best]
                    for(j=best;j>i;j--) order[j]=order[j-1]
                    order[i]=k; label=k
                    if(k=="bench-monitor") label="monitor (group)"
                    if(k=="bench-rendering") label="rendering (group)"
                    printf "%-23s %12d KiB%s\n",label,peak[k],(k=="crc64_512m" ? " (fixture-heavy; excluded)" : "")
                    if(k!="crc64_512m" && (!eligible || peak[k]>highest)) {
                        eligible=1; highest=peak[k]; name=label
                    }
                }
                if(n) {
                    print rule
                    if(eligible) printf "Highest peak: %s (%.2f MiB)\n",name,highest/1024
                    else print "Highest peak: N/A (no eligible workloads)"
                } else print "No measured samples."
            }' "$work/rss/samples"
    done
    printf '\nMaximum measured sample RSS; grouped cases share a process.\n'
    printf 'PTY rows measure the application child; other rows include setup.\n' 
fi
if ((${#failed[@]})) || [[ -s $work/failures ]]; then
    exit 1
fi
