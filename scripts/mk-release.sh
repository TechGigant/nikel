#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Collects what installer/nikel-install needs into out/release/: the two kernels WITHOUT a
# device tree behind them (the installer appends the stock one from the user's ROM), the two
# ramdisks, the Android partition images and SHA256SUMS. Nothing of Xiaomi's or MediaTek's
# may end up here: the vendor image must come from a sync without NIKEL_BAKE.
#
# Needs: NIKEL_STORAGE=emmc scripts/build-android-kernel.sh and build-recovery-kernel.sh, and
# "m ramdisk recoveryimage vendorimage systemimage systemextimage productimage
# superimage_empty" in the LineageOS tree with NIKEL_STORAGE=emmc.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
P=${ANDROID_PRODUCT_OUT:-${LINEAGE_TREE:-$ROOT/../lineage-24/android/lineage}/out/target/product/nikel}
O=$ROOT/out/release
K=$ROOT/out/android-emmc
R=$ROOT/out/recovery-emmc

v=$(cat "$ROOT/out/linux-android/include/config/kernel.release")
[[ $(cat "$ROOT/out/linux-recovery/include/config/kernel.release") == "$v" ]] ||
	{ echo "the Android and the recovery kernel are not the same version" >&2; exit 1; }
grep -q 'CONFIG_BUILTIN_DTB_NAME="mediatek/mt6797-xiaomi-nikel-recovery-emmc"' "$ROOT/out/linux-recovery/.config" ||
	{ echo "out/linux-recovery is not the eMMC recovery kernel" >&2; exit 1; }
[[ $(modinfo -F vermagic "$P/vendor/lib/modules/wlan_gen3.ko" | cut -d' ' -f1) == "$v" ]] ||
	{ echo "the vendor image's modules are not built for $v" >&2; exit 1; }
for f in WMT_SOC.cfg WIFI_RAM_CODE_6797 pcm_suspend.bin WIFI BT_Addr ROMv3_patch_1_0_hdr.bin; do
	[[ ! -e $P/vendor/firmware/$f ]] || { echo "vendor has $f baked in: sync without NIKEL_BAKE and rebuild" >&2; exit 1; }
done
grep -q "by-name/para" "$P/vendor/etc/fstab.nikel" ||
	{ echo "the Android build in $P was not made with NIKEL_STORAGE=emmc" >&2; exit 1; }

rm -rf "$O"
mkdir -p "$O"
cp "$K/Image.gz" "$O/kernel-boot.gz"
if command -v zopfli > /dev/null; then zopfli -c "$ROOT/out/linux-recovery/arch/arm64/boot/Image" > "$O/kernel-recovery.gz"
else cp "$R/Image.gz" "$O/kernel-recovery.gz"; fi
cp "$P/ramdisk.img" "$O/ramdisk-boot.img"
xz --check=crc32 --arm64 --lzma2=preset=9e,dict=64MiB -c < "$P/ramdisk-recovery.cpio" > "$O/ramdisk-recovery.img"
cp "$P"/{super_empty,system,system_ext,product,vendor}.img "$O/"
echo "$v" > "$O/KERNEL"
(cd "$O" && sha256sum *.gz *.img > SHA256SUMS)
du -sh "$O"
cat "$O/SHA256SUMS" | cut -c1-12,65-
