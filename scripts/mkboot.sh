#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
#
# Wrap out/Image.gz-dtb (+ optional initramfs) into an Android boot image for nikel's LK.
#
# Usage:
#   scripts/mkboot.sh [-k kernel] [-r ramdisk.cpio.gz] [-c "extra cmdline"] [-o out/boot.img]
#
# This script ONLY creates a file. It never talks to the device.
# During development: RAM-boot the result with `fastboot boot out/boot.img`.
# Do NOT flash it.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
KERNEL=$ROOT/out/Image.gz-dtb
RAMDISK=
EXTRA_CMDLINE=
OUTPUT=$ROOT/out/boot.img

while getopts "k:r:c:o:h" opt; do
	case $opt in
	k) KERNEL=$OPTARG ;;
	r) RAMDISK=$OPTARG ;;
	c) EXTRA_CMDLINE=$OPTARG ;;
	o) OUTPUT=$OPTARG ;;
	*) sed -n '3,11p' "$0"; exit 1 ;;
	esac
done

# ---------------------------------------------------------------------------
# Layout copied from the stock MIUI V10.2.1.0 boot.img / recovery.img (identical
# in both; see HARDWARE.md).
#   kernel  0x40080000  Image must end below the tags/DTB at 0x44000000
#   ramdisk 0x45000000  at most 16 MiB before LK's own memory at 0x46000000
#   tags    0x44000000  (vendor reserved regions follow from 0x44400000)
# ---------------------------------------------------------------------------
HEADER_VERSION=0
BASE=0x40000000
KERNEL_OFFSET=0x00080000
RAMDISK_OFFSET=0x05000000
SECOND_OFFSET=0x00f00000
TAGS_OFFSET=0x04000000
PAGESIZE=2048
# LK looks for "bootopt=" anywhere in the header's command line and takes the 64-bit path if
# its third field says 64 (lk app/mt_boot/mt_boot.c, platform_parse_bootopt). It does so on the
# image it loads from a partition; for `fastboot boot` the boot partition's own header has
# already decided. Kept in every image all the same.
BASE_CMDLINE="bootopt=64S3,32N2,64N2"
# LK's command line buffer is 600 bytes and its own parameters take about 400 of them. With
# `fastboot boot` the whole header field is appended first (refused above 598 in total) and
# LK's later parameters are then written without a bounds check: a long header makes LK write
# past its buffer. From a partition only the first 99 characters of the header are passed.
CMDLINE_WARN=200

KERNEL_LIMIT=$((0x44000000 - 0x40080000))
RAMDISK_LIMIT=$((0x46000000 - 0x45000000))
# LK gunzips the kernel itself into a buffer of exactly 0x1C00000 bytes (mt_boot.c, checked in
# the phone's lk.bin); one byte more and it hangs until its watchdog resets the phone.
DECOMP_LIMIT=$((0x1c00000))

[[ -f $KERNEL ]] || { echo "kernel $KERNEL not found; run scripts/build-kernel.sh" >&2; exit 1; }

# arm64 Image header: image_size is the u64 at offset 16. (pipefail off: head closes the pipe.)
image_size=$(set +o pipefail; gzip -dc "$KERNEL" 2>/dev/null | head -c 24 | od -An -t u8 -j 16 | tr -d ' ')
if [[ -z $image_size ]] || (( image_size > KERNEL_LIMIT )); then
	echo "mkboot.sh: kernel image_size ${image_size:-?} exceeds $KERNEL_LIMIT bytes" >&2
	exit 1
fi
decomp=$(set +o pipefail; gzip -dc "$KERNEL" 2>/dev/null | wc -c)
if (( decomp > DECOMP_LIMIT )); then
	echo "mkboot.sh: Image is $decomp bytes uncompressed, LK's limit is $DECOMP_LIMIT" >&2
	exit 1
fi
full_cmdline="${BASE_CMDLINE}${EXTRA_CMDLINE:+ $EXTRA_CMDLINE}"
if (( ${#full_cmdline} > CMDLINE_WARN )); then
	echo "mkboot.sh: WARNING: command line of ${#full_cmdline} characters; above about $CMDLINE_WARN LK overruns its buffer with fastboot boot" >&2
fi
if [[ -n $RAMDISK ]] && (( $(stat -c %s "$RAMDISK") > RAMDISK_LIMIT )); then
	echo "mkboot.sh: ramdisk larger than $RAMDISK_LIMIT bytes (would reach LK at 0x46000000)" >&2
	exit 1
fi

args=(
	--header_version "$HEADER_VERSION"
	--kernel "$KERNEL"
	--base "$BASE"
	--kernel_offset "$KERNEL_OFFSET"
	--ramdisk_offset "$RAMDISK_OFFSET"
	--second_offset "$SECOND_OFFSET"
	--tags_offset "$TAGS_OFFSET"
	--pagesize "$PAGESIZE"
	--cmdline "${BASE_CMDLINE}${EXTRA_CMDLINE:+ $EXTRA_CMDLINE}"
	--output "$OUTPUT"
)
[[ -n $RAMDISK ]] && args+=(--ramdisk "$RAMDISK")

mkbootimg "${args[@]}"

# AOSP mkbootimg writes 0 as the load address of absent ramdisk/second images. `fastboot boot`
# refuses a ramdisk address below 0x40000000 even for an image without ramdisk, so put it back
# (v0 header: ramdisk_addr @20, little-endian u32). second_addr @28 is never read by LK; it is
# set as in the stock images.
put_le32() {
	printf "$(printf '\\x%02x\\x%02x\\x%02x\\x%02x' $(($2 & 255)) $(($2 >> 8 & 255)) \
		$(($2 >> 16 & 255)) $(($2 >> 24 & 255)))" |
		dd of="$OUTPUT" bs=1 seek="$1" conv=notrunc status=none
}
put_le32 20 $((BASE + RAMDISK_OFFSET))
put_le32 28 $((BASE + SECOND_OFFSET))
ls -l "$OUTPUT"
