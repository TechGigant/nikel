#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Images for an installation on the eMMC: out/emmc/boot.img and
# out/emmc/recovery.img, each for its 16 MiB partition.
#
# From a partition LK takes the device tree appended to the kernel and insists on its own
# fixups working, which our tree does not pass; so the image carries the STOCK tree (a vendor
# file we do not ship: STOCK_DTB, default a copy taken from the phone; an installer
# takes it from the user's own boot partition). The kernel then replaces LK's tree by the one
# built into it and takes its parameters from there (LK passes 99 characters of a header's
# command line), so the header carries none.
#
# Needs: NIKEL_STORAGE=emmc scripts/build-android-kernel.sh, NIKEL_STORAGE=emmc
# scripts/build-recovery-kernel.sh, and an Android build made with NIKEL_STORAGE=emmc.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
P=${ANDROID_PRODUCT_OUT:-${LINEAGE_TREE:-$ROOT/../lineage-24/android/lineage}/out/target/product/nikel}
STOCK_DTB=${STOCK_DTB:-$ROOT/ref/stock/stock.dtb}
O=$ROOT/out/emmc
LIMIT=16777216
mkdir -p "$O"
for f in "$ROOT/out/android-emmc/Image.gz" "$ROOT/out/linux-recovery/arch/arm64/boot/Image" \
	"$P/ramdisk.img" "$P/ramdisk-recovery.cpio" "$STOCK_DTB"; do
	[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done
# the trees built into the two kernels must be the eMMC variants
grep -q 'CONFIG_BUILTIN_DTB_NAME="mediatek/mt6797-xiaomi-nikel-recovery-emmc"' "$ROOT/out/linux-recovery/.config" ||
	{ echo "out/linux-recovery is not the eMMC recovery kernel" >&2; exit 1; }
strings "$ROOT/out/android-emmc/mt6797-xiaomi-nikel-android-emmc.dtb" | grep -q "super_partition=system" ||
	{ echo "out/android-emmc does not hold the eMMC variant" >&2; exit 1; }
grep -q "by-name/para" "$P/vendor/etc/fstab.nikel" 2>/dev/null ||
	{ echo "the Android build in $P was not made with NIKEL_STORAGE=emmc" >&2; exit 1; }

cat "$ROOT/out/android-emmc/Image.gz" "$STOCK_DTB" > "$O/boot-kernel"
"$ROOT/scripts/mkboot.sh" -k "$O/boot-kernel" -r "$P/ramdisk.img" -c "" -o "$O/boot.img" > /dev/null

if command -v zopfli > /dev/null; then
	[ "$O/recovery-Image.gz" -nt "$ROOT/out/linux-recovery/arch/arm64/boot/Image" ] ||
		zopfli -c "$ROOT/out/linux-recovery/arch/arm64/boot/Image" > "$O/recovery-Image.gz"
else
	gzip -9 -c "$ROOT/out/linux-recovery/arch/arm64/boot/Image" > "$O/recovery-Image.gz"
fi
cat "$O/recovery-Image.gz" "$STOCK_DTB" > "$O/recovery-kernel"
xz --check=crc32 --arm64 --lzma2=preset=9e,dict=64MiB -c < "$P/ramdisk-recovery.cpio" > "$O/ramdisk-recovery.cpio.xz"
"$ROOT/scripts/mkboot.sh" -k "$O/recovery-kernel" -r "$O/ramdisk-recovery.cpio.xz" -c "" -o "$O/recovery.img" > /dev/null

for i in boot recovery; do
	s=$(stat -c %s "$O/$i.img")
	echo "$O/$i.img: $s bytes ($((s * 100 / LIMIT)) % of the partition)"
	(( s <= LIMIT )) || { echo "$i.img is too large for its partition" >&2; exit 1; }
done
