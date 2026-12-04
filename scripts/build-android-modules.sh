#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# The four vendor connectivity modules (vendor-modules/) and our suspend module (local-modules/spm)
# for the Android kernel: clang, against
# out/linux-android (scripts/build-android-kernel.sh first). They are built from a copy of the
# sources in out/android-modules/src, so that the GCC objects of the Alpine kernel's build,
# which live next to the sources, stay as they are. Result: out/android/modules/*.ko, stripped
# of debug info, in load order in out/android/modules/modules.load.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
# The same build identity on every machine, and no home directory in the image (the Rust core
# library carries its source paths in panic messages)
export KBUILD_BUILD_USER=nikel KBUILD_BUILD_HOST=build
export KRUSTFLAGS="${KRUSTFLAGS:-} --remap-path-prefix=$HOME=/build"
# headers used from an external module build would carry the absolute path of the tree
export KCFLAGS="-fmacro-prefix-map=$ROOT/linux/= -fmacro-prefix-map=$ROOT/="
[ -x "$HOME/.cargo/bin/rustc" ] && export PATH="$HOME/.cargo/bin:$PATH"
KB=$ROOT/out/linux-android
SRC=$ROOT/out/android-modules/src
# NIKEL_STORAGE=emmc: beside the eMMC variant of the kernel (same sources, same build tree)
case ${NIKEL_STORAGE:-sd} in sd) DST=$ROOT/out/android/modules ;; emmc) DST=$ROOT/out/android-emmc/modules ;; *) echo "NIKEL_STORAGE must be sd or emmc" >&2; exit 1 ;; esac
MK=(make -C "$ROOT/linux" O="$KB" ARCH=arm64 LLVM=1 -j"$(nproc)")
# NIKEL_CONN=gpl: the connectivity modules from vendor-modules-gpl/ (the port on SHIFT's GPL release),
# result in a directory of its own (modules-gpl)
case ${NIKEL_CONN:-vendor} in
vendor) CONN=$ROOT/vendor-modules; LOAD="btif/common/mtk_btif connectivity-common/mtk_wmt wlan/gen3/wlan_gen3 bt-hci/btmtk_stp" ;;
gpl) CONN=$ROOT/vendor-modules-gpl; SRC=$ROOT/out/android-modules/src-gpl; DST=$DST-gpl; LOAD="btif/common/mtk_btif common/mtk_wmt wlan/gen3/wlan_gen3 bt-hci/btmtk_stp" ;;
*) echo "NIKEL_CONN must be vendor or gpl" >&2; exit 1 ;;
esac

[ -f "$KB/vmlinux.symvers" ] || { echo "no Android kernel build in $KB" >&2; exit 1; }
mkdir -p "$SRC" "$DST"
cp "$KB/vmlinux.symvers" "$KB/Module.symvers"
# scripts/module.lds and the module tools (the kernel script builds Image.gz only)
"${MK[@]}" modules_prepare > "$ROOT/out/android-modules/prepare.log" 2>&1
rsync -a --delete --exclude '*.o' --exclude '*.ko' --exclude '*.mod' --exclude '*.mod.c' \
	--exclude '*.cmd' --exclude Module.symvers --exclude modules.order \
	--exclude firmware --exclude spm-firmware --exclude /spm "$CONN/" "$SRC/"
# our own suspend module (local-modules/spm), independent of the four above
mkdir -p "$SRC/spm"
cp "$ROOT/local-modules/spm/Kbuild" "$ROOT/local-modules/spm/nikel_spm_suspend.c" "$SRC/spm/"
LOAD="$LOAD spm/nikel_spm_suspend"
for k in $LOAD; do
	d=$(dirname "$k")
	log=$ROOT/out/android-modules/build-${NIKEL_CONN:-vendor}-${d//\//-}.log
	"${MK[@]}" M="$SRC/$d" modules > "$log" 2>&1 ||
		{ grep -B2 -A8 -E ' error|Error ' "$log" | head -40; exit 1; }
done
v=$(cat "$KB/include/config/kernel.release")
rm -f "$DST"/*.ko
: > "$DST/modules.load"
for k in $LOAD; do
	[[ $(modinfo -F vermagic "$SRC/$k.ko" | cut -d' ' -f1) == "$v" ]] || { echo "$k.ko: not $v" >&2; exit 1; }
	llvm-strip --strip-debug -o "$DST/$(basename "$k").ko" "$SRC/$k.ko"
	basename "$k.ko" >> "$DST/modules.load"
done
echo "modules for $v:"
ls -l "$DST"
