#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copy the Android device configuration of this repository, the prebuilt Android kernel and its
# out-of-tree modules, the connectivity firmware and this phone's NVRAM records into the
# LineageOS tree.   android-sync.sh [lineage tree]
# The NVRAM files (Wi-Fi calibration with the MAC address, Bluetooth address) come from
# backup/nvram-extract/, which git ignores; they end up only in the LineageOS tree's copy.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TREE=${1:-${LINEAGE_TREE:-$ROOT/../lineage-24/android/lineage}}
DST=$TREE/device/xiaomi/nikel
# NIKEL_STORAGE=emmc takes the eMMC variant of the kernel; the same value has to be in the
# environment of the Android build (BoardConfig.mk).
case ${NIKEL_STORAGE:-sd} in sd) O=$ROOT/out/android ;; emmc) O=$ROOT/out/android-emmc ;; *) echo "NIKEL_STORAGE must be sd or emmc" >&2; exit 1 ;; esac
K=$O/Image.gz-dtb
# NIKEL_CONN=gpl: the connectivity modules built from vendor-modules-gpl/
case ${NIKEL_CONN:-vendor} in vendor) M=$O/modules ;; gpl) M=$O/modules-gpl ;; *) echo "NIKEL_CONN must be vendor or gpl" >&2; exit 1 ;; esac
[ -f "$K" ] || { echo "no Android kernel: run scripts/build-android-kernel.sh first" >&2; exit 1; }
v=$(cat "$ROOT/out/linux-android/include/config/kernel.release")
for k in "$M"/*.ko; do
	[[ $(modinfo -F vermagic "$k" | cut -d' ' -f1) == "$v" ]] ||
		{ echo "$k is not built for $v: run scripts/build-android-modules.sh" >&2; exit 1; }
done
mkdir -p "$DST/prebuilt" "$DST/firmware" "$DST/nvram"
rsync -a --delete --exclude prebuilt --exclude firmware --exclude nvram \
	"$ROOT/android/device/xiaomi/nikel/" "$DST/"
rm -f "$DST"/prebuilt/*.ko
cp "$K" "$DST/prebuilt/Image.gz-dtb"
cp "$M"/*.ko "$DST/prebuilt/"
# NIKEL_BAKE=1: firmware and this phone's NVRAM records into the image (development only; a
# release image has neither, the phone takes them from cust and nvdata)
rm -f "$DST"/firmware/* "$DST"/nvram/*
if [[ ${NIKEL_BAKE:-0} == 1 ]]; then
	rsync -a --delete "$ROOT/vendor-modules/firmware/" "$DST/firmware/"
	# The stock SPM microcode for the suspend module (never published)
	cp "$ROOT/vendor-modules/spm-firmware/pcm_suspend.bin" "$DST/firmware/"
	# Camera module tuning extracted from the stock software (never published; made by
	# research/camera-tuning/libcameracustom/tools into out/camera-tuning/)
	for f in "$ROOT"/out/camera-tuning/mt6797-cam-*.bin; do
		[[ -f $f ]] && cp "$f" "$DST/firmware/"
	done
	for f in WIFI BT_Addr; do
		if [[ -f $ROOT/backup/nvram-extract/$f ]]; then cp "$ROOT/backup/nvram-extract/$f" "$DST/nvram/"
		else echo "note: backup/nvram-extract/$f missing, Wi-Fi/Bluetooth will lack it" >&2; fi
	done
fi
# Our few changes to LineageOS's own repositories (android/patches/README.md)
TREE_ROOT=${DST%/device/xiaomi/nikel}
while IFS= read -r p; do
	repo=$(dirname "${p#"$ROOT/android/patches/"}")
	if git -C "$TREE_ROOT/$repo" apply --reverse --check "$p" 2>/dev/null; then
		continue
	fi
	git -C "$TREE_ROOT/$repo" apply "$p" || { echo "patch does not apply: $p" >&2; exit 1; }
	echo "applied $(basename "$p") to $repo"
done < <(find "$ROOT/android/patches" -name '*.patch' | sort)

echo "synced to $DST (kernel $v, $(stat -c %s "$K") bytes; $(ls "$DST"/prebuilt/*.ko | wc -l) modules)"
