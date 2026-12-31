#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Runs the converter backend and CLI regression tests in a private sandbox.

set -eu
if [ "$#" -ne 3 ]; then
    echo "Usage: $0 CONVERTER_BINARY ISOCMD_BINARY CLI_TEST_BINARY" >&2
    exit 2
fi
binary=$(realpath "$1")
app=$(realpath "$2")
runner=$(realpath "$3")
test_dir=$(realpath "$(dirname "$0")/..")
. "$test_dir/common/sandbox.sh"
setup_sandbox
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

mkdir -p descriptor-only
cp "$sample" descriptor-only/raw.CCD

# No complete payload means no output and no database import.
mkdir no-payload
: > no-payload/empty.bin
head -c 1 "$sample" > no-payload/one.img
head -c 2351 "$sample" > no-payload/short.IMG
head -c 2352 "$sample" > no-payload/marker.img
printf '\342' | dd of=no-payload/marker.img bs=1 seek=15 conv=notrunc status=none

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
        dd if=mdf-raw of="$mdf_input" bs="$stride" count="$count" status=none
        if [ "$layout" != audio2448 ]; then
            dd if=mdf-expected of="$mdf_input.expected" bs="$payload_size" count="$count" status=none
        fi
        # An incomplete trailing sector must remain excluded from the output.
        if [ "$count" -eq 259 ]; then printf '\000\377trailer' >> "$mdf_input"; fi

    done
done

# UIF recursive discovery, uppercase extension and exact ISO bytes.
mkdir -p uif-images
cp sector-a uif-images/sample.UIF
printf '\142\154\150\162\040\000\000\000\000\000\000\000\001\000\000\000\000\000\000\000\000\000\000\000\000\010\000\000\000\000\000\000\001\000\000\000\001\000\000\000\142\142\151\163\100\000\000\000\001\000\010\000\000\000\000\000\001\000\000\000\000\010\000\000\000\000\000\000\000\010\000\000\000\000\000\000\150\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000' >> uif-images/sample.UIF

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

# Unknown CDI trailing data is excluded; a truncated declared volume must fail.
cp legacy-images/sample.CDI trailing.CDI
head -c 4096 /dev/zero | tr '\000' T >> trailing.CDI

dd if=legacy-images/sample.CDI of=truncated.CDI bs=2048 count=169 status=none

# Supported case-distinct extensions produce separate outputs; CCD is ignored.
mkdir -p same.name
for ext in bin img ccd IMG; do
    cp "$sample" "same.name/game.$ext"
done
printf 'keep old ISO' > same.name/game.iso

mkdir -p 'database; imports'
import_dir="$PWD/database; imports"
cp "$sample" "$import_dir/new.img"
cp "$sample" "$import_dir/skip.img"
cp expected.iso "$import_dir/skip_img.iso"
cp broken.img "$import_dir/broken.img"


"$runner" "$app" converters
