#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs the converter backend and CLI regression tests in a private sandbox.

set -eu
if [ "$#" -ne 2 ]; then
    echo "Usage: $0 CONVERTER_BINARY ISOCMD_BINARY" >&2
    exit 2
fi
binary=$(realpath "$1")
app=$(realpath "$2")
test_dir=$(realpath "$(dirname "$0")/..")
. "$test_dir/common/sandbox.sh"
setup_sandbox
cli_test_source=tests/converters/run.sh
. "$test_dir/common/cli.sh"
timeout -k 5s 180s "$binary"

# Real CLI dispatch with deterministic raw sectors, no device writes.
mkdir -p images/nested empty
mkfifo not-image
printf 'unsupported' > unsupported.txt
dd if=/dev/zero of=images/nested/sample.img bs=2352 count=2 status=none
printf '\001' | dd of=images/nested/sample.img bs=1 seek=15 conv=notrunc status=none
printf '\001' | dd of=images/nested/sample.img bs=1 seek=2367 conv=notrunc status=none
head -c 2048 /dev/zero | tr '\000' A > sector-a
head -c 2048 /dev/zero | tr '\000' B > sector-b
dd if=sector-a of=images/nested/sample.img bs=1 seek=16 conv=notrunc status=none
dd if=sector-b of=images/nested/sample.img bs=1 seek=2368 conv=notrunc status=none
cat sector-a sector-b > expected.iso
sample="$PWD/images/nested/sample.img"
output="$PWD/images/nested/sample_img.iso"
database="$HOME/.local/share/isocmd/database/iso_commander_database.txt"
# A complete second sector with mode zero makes conversion fail after writing
# the first sector; the CLI must remove the partial ISO.
cp "$sample" broken.img
printf '\000' | dd of=broken.img bs=1 seek=2367 conv=notrunc status=none

# Format selection is extension-specific, including aliases sharing a backend.
mkdir -p selected/nested
cp "$sample" selected/one.BIN
cp "$sample" selected/nested/two.img
cp "$sample" selected/surface.img
cp "$sample" selected/three.ccd
cp "$sample" selected/four.bin
cp broken.img selected/broken.nrg
cli_run 'c2iso: selected extensions, depth and duplicate flags' 0 c2iso --silent --bin --bin -d0 "$PWD/selected"
cli_empty stdout; cli_empty stderr
cmp expected.iso selected/one_BIN.iso || cli_fail 'incorrect selected BIN bytes'
[ ! -e selected/nested/two_img.iso ] || cli_fail 'depth ignored'
[ ! -e selected/surface_img.iso ] || cli_fail 'unselected IMG converted'
cmp expected.iso selected/four_bin.iso || cli_fail 'incorrect selected BIN bytes'
rm selected/four_bin.iso
[ ! -e selected/three_ccd.iso ] || cli_fail 'unselected CCD converted'
cli_pass
cli_run 'c2iso: IMG selection and explicit excluded operand' 0 c2iso --img --silent "$PWD/selected" "$PWD/selected/broken.nrg"
cli_empty stdout; cli_empty stderr
cmp expected.iso selected/nested/two_img.iso || cli_fail 'incorrect selected IMG bytes'
cmp expected.iso selected/surface_img.iso || cli_fail 'incorrect selected IMG bytes'
[ ! -e selected/three_ccd.iso ] || cli_fail 'unselected CCD converted'
[ ! -e selected/four_bin.iso ] || cli_fail 'unselected BIN converted'
[ ! -e selected/broken_nrg.iso ] || cli_fail 'unselected NRG converted'
grep -Fxq "$PWD/selected/nested/two_img.iso" "$database" || cli_fail 'selected output not imported'
cli_pass
cli_run 'c2iso: combined BIN and IMG flags' 0 c2iso --bin --img --silent "$PWD/selected/four.bin" "$PWD/selected/surface.img"
cli_empty stdout; cli_empty stderr
cmp expected.iso selected/four_bin.iso || cli_fail 'incorrect selected BIN bytes'
cmp expected.iso selected/surface_img.iso || cli_fail 'incorrect selected IMG bytes'
cli_pass
cli_run 'c2iso: filtered explicit file spacing' 0 c2iso --mdf "$sample"
printf '\nNo convertible image files found.\n\n' >expected-notice
cmp expected-notice cli.stdout || cli_fail 'incorrect standalone notice spacing'
cli_empty stderr
cli_pass
cli_run 'c2iso: no matching format' 0 c2iso --mdf "$PWD/selected"
cli_has stdout 'No convertible image files found.'; cli_empty stderr; cli_pass
mkdir -p descriptor-only
cp "$sample" descriptor-only/raw.CCD
cli_run 'c2iso: unfiltered directory ignores CCD' 0 c2iso "$PWD/descriptor-only"
cli_has stdout 'No convertible image files found.'; cli_empty stderr; cli_pass
cli_run 'c2iso: explicit CCD rejected' 1 c2iso "$PWD/descriptor-only/raw.CCD"
cli_has stderr 'is not a supported image'; cli_pass
[ -z "$(find descriptor-only -name '*.iso' -print)" ] || cli_fail 'CCD converted'
rm -rf descriptor-only selected
# Grouped conversion discovery reports one error for each failing root.
if [ "$(id -u)" -ne 0 ]; then
    mkdir -p restricted/blocked-a restricted/blocked-b restricted/readable/nested
    chmod 000 restricted/blocked-a restricted/blocked-b
    cli_run 'c2iso: one error for repeated failed root' 1 c2iso restricted restricted/.
    cli_has stderr "Error traversing path: $PWD/restricted - "
    cli_has stderr 'Permission denied'
    cli_lacks stderr 'Error scanning directory'
    [ "$(grep -c 'Error traversing path:' cli.stderr)" -eq 1 ] || cli_fail 'repeated root error'
    cli_pass

    cp "$sample" restricted/readable/kept.img
    cp "$sample" restricted/readable/nested/deeper.bin
    ln -s "$sample" restricted/readable/ignored.img

    cli_run 'c2iso: explicitly requested descendant survives parent failure' 1 c2iso --img -d1 restricted restricted/readable
    cli_has stdout 'Located 1 image file; Attempting to convert...'
    cli_has stderr "Error traversing path: $PWD/restricted - "
    cmp expected.iso restricted/readable/kept_img.iso || cli_fail 'lost explicit descendant'
    [ ! -e restricted/readable/nested/deeper_bin.iso ] || cli_fail 'ignored format filter'
    [ ! -e restricted/readable/ignored_img.iso ] || cli_fail 'followed discovered symlink'
    cli_pass

    cli_run 'c2iso: silent traversal errors preserve failure status' 1 c2iso --silent restricted/blocked-a
    cli_quiet
    cli_pass
    chmod 700 restricted/blocked-a restricted/blocked-b
fi

rm -f "$database"

# No complete payload means no output and no database import.
mkdir no-payload
: > no-payload/empty.bin
head -c 1 "$sample" > no-payload/one.img
head -c 2351 "$sample" > no-payload/short.IMG
head -c 2352 "$sample" > no-payload/marker.img
printf '\342' | dd of=no-payload/marker.img bs=1 seek=15 conv=notrunc status=none
cli_run 'c2iso: reject empty and short sectors and leading end markers' 1 c2iso "$PWD/no-payload"
cli_summary Conversion 0 4; cli_empty stderr
[ -z "$(find no-payload -name '*.iso' -print)" ] || cli_fail 'empty ISO retained'
[ ! -s "$database" ] || cli_fail 'invalid output imported'
cli_pass

cli_run 'c2iso: no paths' 0 c2iso
printf '\nNo files to c2iso.\n\n' >expected-notice
cmp expected-notice cli.stdout || cli_fail 'incorrect no-path notice spacing'
cli_empty stderr; cli_pass
cli_run 'c2iso: empty directory' 0 c2iso "$PWD/empty"
cli_has stdout 'Scanning directory '; cli_has stdout '(max depth: unlimited)...'
cli_has stdout 'No convertible image files found.'; cli_empty stderr; cli_pass
cli_run 'c2iso: surface scan' 0 c2iso -d0 "$PWD/images"
cli_has stdout '(surface scan)...'; cli_has stdout 'No convertible image files found.'
cli_empty stderr; [ ! -e "$output" ] || cli_fail 'unexpected nested output'; cli_pass
cli_run 'c2iso: verbose success and depth 1' 0 c2iso -d1 "$PWD/images"
cli_has stdout '(max depth: 1)...'; cli_has stdout 'Located 1 image file; Attempting to convert...'
cli_has stdout "✓ c2iso: $output: IMG → ISO"
cli_summary Conversion 1 0; cli_empty stderr
cmp expected.iso "$output" || cli_fail 'incorrect ISO bytes'
grep -Fxq -- "$output" "$database" || cli_fail 'converted ISO missing from database'; cli_pass

printf 'keep-existing-output' > "$output"
: > "$database"
cli_run 'c2iso: verbose existing output skip' 0 c2iso "$sample"
cli_record stdout '– c2iso: ' 'sample.img: ISOalrExists' ': ISOalrExists'
cli_lacks stdout 'IMG → ISO'; cli_summary Conversion 0 0 1; cli_empty stderr
cli_has stdout "] 100% (0/1)"; cli_has stdout "Processed: 0.00 B / "
[ "$(cat "$output")" = 'keep-existing-output' ] || cli_fail 'existing ISO overwritten'
grep -Fxq -- "$output" "$database" || cli_fail 'skipped ISO missing from database'; cli_pass

: > "$database"
cli_run 'c2iso: mixed skip and failure' 1 c2iso "$sample" "$PWD/broken.img"
cli_summary Conversion 0 1 1; cli_has stdout '] 100% (0/2)'
cli_record stdout '– c2iso: ' 'sample.img: ISOalrExists' ': ISOalrExists'
cli_record stdout '✗ c2iso: ' 'broken.img: Failed' ': Failed'
[ ! -e broken_img.iso ] || cli_fail 'partial ISO retained'
[ "$(cat "$database")" = "$output" ] || cli_fail 'incorrect mixed skip/failure database'; cli_pass

cp "$sample" other.img
cli_run 'c2iso: mixed success and skip' 0 c2iso "$sample" "$PWD/other.img"
cli_summary Conversion 1 0 1; cli_has stdout '] 100% (1/2)'
cmp expected.iso other_img.iso || cli_fail 'incorrect ISO bytes'; cli_pass
rm other_img.iso
cli_run 'c2iso: mixed success, skip and failure' 1 c2iso "$sample" "$PWD/other.img" "$PWD/broken.img"
cli_summary Conversion 1 1 1; cli_has stdout '] 100% (1/3)'
cmp expected.iso other_img.iso || cli_fail 'incorrect ISO bytes'
[ ! -e broken_img.iso ] || cli_fail 'partial ISO retained'
[ "$(cat "$output")" = 'keep-existing-output' ] || cli_fail 'existing ISO overwritten'; cli_pass
rm "$output" other.img other_img.iso

cli_run 'c2iso: repeated invalid input paths' 1 c2iso "$PWD/missing.img" "$PWD/unsupported.txt" "$PWD/missing.img" "$PWD/not-image" "$PWD/unsupported.txt" "$PWD/not-image"
expected=$(printf '%s\n' \
    "Warning: '$PWD/missing.img' does not exist, skipping." \
    "Warning: '$PWD/unsupported.txt' is not a supported image (bin/img/mdf/nrg/daa/gbi/uif/b5i/bwi/cdi/pdi), skipping." \
    "Warning: '$PWD/not-image' is not a valid file or directory, skipping.")
[ "$(grep -F 'Warning: ' cli.stderr)" = "$expected" ] || cli_fail 'unexpected conversion path warnings or order'
cli_has stdout 'No convertible image files found.'; cli_lacks stdout 'Conversion summary:'; cli_pass
cli_run 'c2iso: silent repeated invalid paths' 1 c2iso --silent "$PWD/missing.img" "$PWD/missing.img"
cli_quiet; cli_pass

cli_run 'c2iso: backend failure and partial-output cleanup' 1 c2iso "$PWD/broken.img"
cli_record stdout '✗ c2iso: ' 'broken.img: Failed' ': Failed'
cli_summary Conversion 0 1; cli_empty stderr
[ ! -e broken_img.iso ] || cli_fail 'partial ISO retained'; cli_pass

cli_run 'c2iso: mixed backend success and failure' 1 c2iso "$sample" "$PWD/broken.img"
cli_has stdout 'Located 2 image files; Attempting to convert...'
cli_has stdout "✓ c2iso: $output: IMG → ISO"; cli_record stdout '✗ c2iso: ' 'broken.img: Failed' ': Failed'
cli_summary Conversion 1 1; cli_empty stderr
cmp expected.iso "$output" || cli_fail 'valid job failed'; [ ! -e broken_img.iso ] || cli_fail 'partial ISO retained'; cli_pass
rm "$output"

cli_run 'c2iso: mixed validation error and success' 1 c2iso "$PWD/missing.img" "$sample"
cli_has stderr 'does not exist, skipping.'; cli_has stdout "✓ c2iso: $output: IMG → ISO"
# Summary counts dispatched jobs, not path validation errors.
cli_summary Conversion 1 0; cmp expected.iso "$output" || cli_fail 'valid job failed'; cli_pass
rm "$output"

ln -s nested images/alias
ln -s "$PWD/broken.img" images/ignored.img
cli_run 'c2iso: negative depth, symlink exclusion and deduplication' 0 c2iso -d-1 "$PWD/images" "$sample" "$sample"
cli_has stderr 'Warning: Negative depth; using unlimited depth.'
cli_has stdout '(max depth: unlimited)...'; cli_has stdout 'Located 1 image file; Attempting to convert...'
cli_summary Conversion 1 0; cmp expected.iso "$output" || cli_fail 'valid job failed'
[ ! -e images/ignored_img.iso ] || cli_fail 'followed symlink'; cli_pass
rm "$output"

cli_run 'c2iso: silent no paths' 0 c2iso --silent
cli_quiet; cli_pass
cli_run 'c2iso: silent surface scan' 0 c2iso --silent -d0 "$PWD/images"
cli_quiet; [ ! -e "$output" ] || cli_fail 'unexpected nested output'; cli_pass
cli_run 'c2iso: silent depth 1 success' 0 c2iso --silent -d1 "$PWD/images"
cli_quiet; cmp expected.iso "$output" || cli_fail 'incorrect ISO bytes'; cli_pass
rm "$output"
cli_run 'c2iso: silent negative depth and success' 0 c2iso --silent -d-1 "$PWD/images"
cli_quiet; cmp expected.iso "$output" || cli_fail 'incorrect ISO bytes'; cli_pass
rm "$output"
cli_run 'c2iso: negative depth before silent and success' 0 c2iso -d-1 --silent "$PWD/images"
cli_quiet; cmp expected.iso "$output" || cli_fail 'incorrect ISO bytes'; cli_pass
printf 'keep-existing-output' > "$output"
: > "$database"
cli_run 'c2iso: silent existing output' 0 c2iso --silent "$sample"
cli_quiet; [ "$(cat "$output")" = 'keep-existing-output' ] || cli_fail 'existing ISO overwritten'
grep -Fxq -- "$output" "$database" || cli_fail 'silent skipped ISO missing from database'; cli_pass
rm "$output"
cli_run 'c2iso: silent mixed validation and success' 1 c2iso --silent "$PWD/missing.img" "$sample"
cli_quiet; cmp expected.iso "$output" || cli_fail 'valid job failed'; cli_pass
cli_run 'c2iso: silent backend failure' 1 c2iso --silent "$PWD/broken.img"
cli_quiet; [ ! -e broken_img.iso ] || cli_fail 'partial ISO retained'; cli_pass

# Exercise the actual linked application, not only the converter test executable:
# a static LTO build previously removed the MDF payload copy while reporting success.
mkdir -p mdf-images
for layout in data2352 data2448 audio2448; do
    case "$layout" in
        data2352) stride=2352; payload_size=2048; header_size=16; trailer_size=288 ;;
        data2448) stride=2448; payload_size=2048; header_size=16; trailer_size=384 ;;
        audio2448) stride=2448; payload_size=2352; header_size=0; trailer_size=96 ;;
    esac
    # Distinct binary payloads contain NUL and high bytes, not just text.
    { printf '\000\377MDF-A'; head -c "$((payload_size - 7))" /dev/zero | tr '\000' A; } > mdf-a
    { printf '\377\000MDF-B'; head -c "$((payload_size - 7))" /dev/zero | tr '\000' B; } > mdf-b
    for payload in a b; do
        {
            if [ "$header_size" -ne 0 ]; then
                printf '\000\377\377\377\377\377\377\377\377\377\377\000\000\000\000\001'
            fi
            cat "mdf-$payload"
            head -c "$trailer_size" /dev/zero
        } > "mdf-sector-$payload"
        if [ "$stride" -eq 2448 ]; then
            case "$layout" in
                data2448) printf '\200\300\200\200\200\200\200\300\200\200\200\200' ;;
                audio2448) printf '\200\200\200\200\200\200\200\300\200\200\200\200' ;;
            esac | dd of="mdf-sector-$payload" bs=1 seek=2352 conv=notrunc status=none
        fi
    done
    : > mdf-raw
    : > mdf-expected
    i=0
    while [ "$i" -lt 129 ]; do
        cat mdf-sector-a mdf-sector-b >> mdf-raw
        cat mdf-a mdf-b >> mdf-expected
        i=$((i + 1))
    done
    cat mdf-sector-a >> mdf-raw
    cat mdf-a >> mdf-expected
    for count in 20 127 128 129 259; do
        mdf_input="$PWD/mdf-images/$layout-$count.mdf"
        mdf_output="$PWD/mdf-images/$layout-${count}_mdf.iso"
        dd if=mdf-raw of="$mdf_input" bs="$stride" count="$count" status=none
        dd if=mdf-expected of=mdf-expected-current bs="$payload_size" count="$count" status=none
        # An incomplete trailing sector must remain excluded from the output.
        if [ "$count" -eq 259 ]; then printf '\000\377trailer' >> "$mdf_input"; fi
        cli_run "c2iso: MDF $layout ($count sectors)" 0 c2iso --silent "$mdf_input"
        cli_quiet
        cmp mdf-expected-current "$mdf_output" || cli_fail 'incorrect MDF ISO bytes'
        grep -Fxq -- "$mdf_output" "$database" || cli_fail 'converted MDF ISO missing from database'
        cli_pass
    done
done

# UIF recursive discovery, uppercase extension and exact ISO bytes.
mkdir -p uif-images
cp sector-a uif-images/sample.UIF
printf '\142\154\150\162\040\000\000\000\000\000\000\000\001\000\000\000\000\000\000\000\000\000\000\000\000\010\000\000\000\000\000\000\001\000\000\000\001\000\000\000\142\142\151\163\100\000\000\000\001\000\010\000\000\000\000\000\001\000\000\000\000\010\000\000\000\000\000\000\000\010\000\000\000\000\000\000\150\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' >> uif-images/sample.UIF
cli_run 'c2iso: UIF recursive discovery' 0 c2iso --silent "$PWD/uif-images"
cli_quiet; cmp sector-a uif-images/sample_UIF.iso || cli_fail 'incorrect UIF ISO bytes'; cli_pass
# Cooked CDI and raw BlindWrite fixture discovery (including uppercase extensions).
mkdir -p legacy-images
head -c 40960 /dev/zero | tr '\000' C > legacy-expected.iso
printf '\001CD001\001\000' | dd of=legacy-expected.iso bs=1 seek=32768 conv=notrunc status=none
# ISO 9660 volume space size and logical block size (both-endian fields).
printf '\024\000\000\000\000\000\000\024' | dd of=legacy-expected.iso bs=1 seek=32848 conv=notrunc status=none
printf '\000\010\010\000' | dd of=legacy-expected.iso bs=1 seek=32896 conv=notrunc status=none
dd if=/dev/zero of=legacy-images/sample.CDI bs=2048 count=150 status=none
cat legacy-expected.iso >> legacy-images/sample.CDI
# BWI starts at sector zero. Generate Mode 1 sectors with upstream markers.
i=0
while [ "$i" -lt 20 ]; do
    printf '\000\377\377\377\377\377\377\377\377\377\377\000\000\002\001\001'
    dd if=legacy-expected.iso bs=2048 skip="$i" count=1 status=none
    head -c 288 /dev/zero
    i=$((i + 1))
done > legacy-images/sample-bwi.BWI
printf '\000\000\000\000\000\000\000\000\000\000\000\220\000\301\000\022' | dd of=legacy-images/sample-bwi.BWI bs=1 seek=2336 conv=notrunc status=none
# Same layout with the 150-sector B5I pregap and BlindWrite 5 marker.
dd if=/dev/zero of=legacy-images/sample-b5i.B5I bs=2352 count=150 status=none
cat legacy-images/sample-bwi.BWI >> legacy-images/sample-b5i.B5I
printf '\000\000\000\000\000\000\000\000\000\000\000\220\000\110\000\330' | dd of=legacy-images/sample-b5i.B5I bs=1 seek=2336 conv=notrunc status=none
printf '\000\377\377\377\377\377\377\377\377\377\377\000\000\000\001\001' | dd of=legacy-images/sample-b5i.B5I bs=1 seek=2352 conv=notrunc status=none
{ printf 'TTAFMPVOBCDIMG\001\000'; head -c 288 /dev/zero; cat legacy-expected.iso; } > legacy-images/sample-pdi.PDI
cli_run 'c2iso: B5I/BWI/CDI/PDI recursive discovery' 0 c2iso --silent "$PWD/legacy-images"
cli_quiet
for name in sample_CDI sample-bwi_BWI sample-b5i_B5I sample-pdi_PDI; do
    cmp legacy-expected.iso "legacy-images/$name.iso" || cli_fail 'incorrect legacy ISO bytes'
done
cli_pass

# Exercise two full raw batches and a final sector through the linked executable.
# The same Mode 1 payloads have different pregaps and headers in each format.
mkdir -p batch-images
for i in 1 2 3 4 5 6 7; do
    cat legacy-images/sample-bwi.BWI >> batch-raw
    cat legacy-expected.iso >> batch-expected
done
head -c $((129 * 2352)) batch-raw > batch-images/raw.bwi
head -c $((129 * 2048)) batch-expected > batch.iso
for target in batch-images/raw.bwi batch.iso; do
    stride=2352 offset=16
    if [ "$target" = batch.iso ]; then stride=2048 offset=0; fi
    printf '\201\000\000\000\000\000\000\201' | dd of="$target" bs=1 seek=$((16 * stride + offset + 80)) conv=notrunc status=none
    for i in 63 64 65 127 128; do
        printf 'sector-%s' "$i" | dd of="$target" bs=1 seek=$((i * stride + offset)) conv=notrunc status=none
    done
done
dd if=legacy-images/sample-b5i.B5I bs=2352 count=150 status=none > batch-images/raw.b5i
cat batch-images/raw.bwi >> batch-images/raw.b5i
cp batch-images/raw.b5i batch-images/raw.cdi
dd if=batch-images/raw.bwi of=batch-images/raw.cdi bs=16 count=1 conv=notrunc status=none
head -c 304 legacy-images/sample-pdi.PDI > batch-images/raw.pdi
cat batch-images/raw.bwi >> batch-images/raw.pdi
printf '\000' | dd of=batch-images/raw.pdi bs=1 seek=$((304 + 14)) conv=notrunc status=none
cli_run 'c2iso: raw legacy sector batches' 0 c2iso --silent "$PWD/batch-images"
cli_quiet
for ext in b5i bwi cdi pdi; do
    cmp batch.iso "batch-images/raw_${ext}.iso" || cli_fail "incorrect $ext batch payloads"
done
cli_pass

# Unknown CDI trailing data is excluded; a truncated declared volume must fail.
cp legacy-images/sample.CDI trailing.CDI
head -c 4096 /dev/zero | tr '\000' T >> trailing.CDI
cli_run 'c2iso: CDI unknown trailer exclusion' 0 c2iso --silent "$PWD/trailing.CDI"
cli_quiet; cmp legacy-expected.iso trailing_CDI.iso || cli_fail 'CDI trailer entered ISO'; cli_pass
dd if=legacy-images/sample.CDI of=truncated.CDI bs=2048 count=169 status=none
cli_run 'c2iso: truncated CDI declared volume' 1 c2iso --silent "$PWD/truncated.CDI"
cli_quiet; [ ! -e truncated_CDI.iso ] || cli_fail 'truncated ISO retained'; cli_pass

# Supported case-distinct extensions produce separate outputs; CCD is ignored.
mkdir -p same.name
for ext in bin img ccd IMG; do
    cp "$sample" "same.name/game.$ext"
done
printf 'keep old ISO' > same.name/game.iso
cli_run 'c2iso: same basename, distinct extensions' 0 c2iso "$PWD/same.name"
cli_summary Conversion 3 0; cli_empty stderr
for ext in bin img IMG; do
    cmp expected.iso "same.name/game_$ext.iso" || cli_fail 'incorrect suffixed ISO bytes'
done
[ ! -e same.name/game_ccd.iso ] || cli_fail 'CCD descriptor converted'
[ "$(cat same.name/game.iso)" = 'keep old ISO' ] || cli_fail 'unsuffixed ISO overwritten'; cli_pass

# Database import is independent of verbosity and aggregate exit status.
# Retain the existing database so the checks also cover merging and deduplication.
mkdir -p 'database; imports'
import_dir="$PWD/database; imports"
cp "$sample" "$import_dir/new.img"
cp "$sample" "$import_dir/skip.img"
cp expected.iso "$import_dir/skip_img.iso"
cp broken.img "$import_dir/broken.img"
sort "$database" > database-before
cli_run 'c2iso: silent database import with success, skip and failure' 1 c2iso --silent "$import_dir"
cli_quiet
cmp expected.iso "$import_dir/new_img.iso" || cli_fail 'incorrect imported ISO bytes'
[ ! -e "$import_dir/broken_img.iso" ] || cli_fail 'partial ISO retained'
{ cat database-before; printf '%s\n' "$import_dir/new_img.iso" "$import_dir/skip_img.iso"; } | sort > database-expected
sort "$database" > database-actual
cmp database-expected database-actual || cli_fail 'incorrect database entries after partial success'
cli_pass

# A successful reconversion of an already registered path must not duplicate it.
rm "$import_dir/new_img.iso"
cli_run 'c2iso: database deduplication on reconversion' 0 c2iso "$import_dir/new.img"
cli_summary Conversion 1 0; cli_empty stderr
sort "$database" > database-actual
cmp database-expected database-actual || cli_fail 'database changed on reconversion'
cli_pass

# Already registered skipped outputs must not duplicate database entries.
cli_run 'c2iso: database unchanged after skip and failure' 1 c2iso --silent "$import_dir"
cli_quiet
sort "$database" > database-actual
cmp database-expected database-actual || cli_fail 'database changed after already registered skips'
cli_pass

cp "$sample" "$import_dir/validation.img"
cli_run 'c2iso: database import despite input validation error' 1 c2iso --silent "$import_dir/missing.img" "$import_dir/validation.img"
cli_quiet
{ cat database-expected; printf '%s\n' "$import_dir/validation_img.iso"; } | sort > database-expected-next
sort "$database" > database-actual
cmp database-expected-next database-actual || cli_fail 'successful ISO not imported after validation error'
cli_pass

# Independent CLI processes share HOME but convert distinct inputs. Each also
# registers the same existing output, exercising cross-process deduplication.
cli_case='c2iso: concurrent database registration'
mkdir parallel
cp "$sample" parallel/shared.img
cp expected.iso parallel/shared_img.iso
cp database-expected-next parallel-expected
printf '%s\n' "$PWD/parallel/shared_img.iso" >> parallel-expected
pids=''
for i in 1 2 3 4 5 6 7 8; do
    cp "$sample" "parallel/$i.img"
    printf '%s\n' "$PWD/parallel/${i}_img.iso" >> parallel-expected
    timeout -k 2s 30s "$app" c2iso --silent "$PWD/parallel/$i.img" \
        "$PWD/parallel/shared.img" </dev/null >"parallel/$i.stdout" 2>"parallel/$i.stderr" &
    pids="$pids $!"
done
failed=0
for pid in $pids; do
    wait "$pid" || failed=1
done
[ "$failed" -eq 0 ] || cli_fail 'concurrent conversion failed'
for i in 1 2 3 4 5 6 7 8; do
    cmp expected.iso "parallel/${i}_img.iso" || cli_fail 'incorrect parallel ISO bytes'
    [ ! -s "parallel/$i.stdout" ] && [ ! -s "parallel/$i.stderr" ] || {
        cat "parallel/$i.stdout" "parallel/$i.stderr" >&2
        cli_fail 'unexpected parallel CLI output'
    }
done
sort parallel-expected > database-expected
sort "$database" > database-actual
cmp database-expected database-actual || cli_fail 'lost or duplicated concurrent database entries'
[ -f "$database.lock" ] || cli_fail 'persistent writer lock missing'
cli_pass

# First-use initialization: independent processes share a fresh HOME per round.
cli_case='c2iso: concurrent database directory initialization'
for round in 1 2 3; do
    fresh="$PWD/fresh-$round"
    mkdir -p "$fresh/home" "$fresh/config" "$fresh/data" "$fresh/cache"
    fresh_database="$fresh/home/.local/share/isocmd/database/iso_commander_database.txt"
    : > "$fresh/expected"
    for i in $(seq 1 16); do
        cp "$sample" "$fresh/$i.img"
        printf '%s\n' "$fresh/${i}_img.iso" >> "$fresh/expected"
    done
    pids=''
    for i in $(seq 1 16); do
        HOME="$fresh/home" XDG_CONFIG_HOME="$fresh/config" \
            XDG_DATA_HOME="$fresh/data" XDG_CACHE_HOME="$fresh/cache" \
            timeout -k 2s 30s "$app" c2iso --silent "$fresh/$i.img" \
            </dev/null >"$fresh/$i.stdout" 2>"$fresh/$i.stderr" &
        pids="$pids $!"
    done
    failed=0
    for pid in $pids; do
        wait "$pid" || failed=1
    done
    [ "$failed" -eq 0 ] || cli_fail 'concurrent first-use conversion failed'
    for i in $(seq 1 16); do
        cmp expected.iso "$fresh/${i}_img.iso" || cli_fail 'incorrect first-use ISO bytes'
        [ ! -s "$fresh/$i.stdout" ] && [ ! -s "$fresh/$i.stderr" ] || {
            cat "$fresh/$i.stdout" "$fresh/$i.stderr" >&2
            cli_fail 'unexpected first-use CLI output'
        }
    done
    [ -f "$fresh_database.lock" ] || cli_fail 'first-use writer lock missing'
    sort "$fresh/expected" > "$fresh/expected-sorted"
    sort "$fresh_database" > "$fresh/actual" || cli_fail 'first-use database missing'
    cmp "$fresh/expected-sorted" "$fresh/actual" || cli_fail 'lost or duplicated first-use database entries'
done
cli_pass
