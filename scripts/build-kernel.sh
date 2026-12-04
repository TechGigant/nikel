#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0
#
# Build a mainline arm64 kernel for the Xiaomi Redmi Note 4 MTK ("nikel", MT6797).
#
# Produces in $OUT (default: out/):
#   Image.gz              compressed kernel
#   <dtb>.dtb             the device tree blob
#   <dtb>-lk.dtb          the same blob with free space for LK's fixups
#   Image.gz-dtb          Image.gz with the padded DTB appended (what the stock LK expects)
#
# Usage:
#   scripts/build-kernel.sh [make targets...]
#
# Environment:
#   DTB=mediatek/mt6797-xiaomi-nikel  DT to build/append (path below arch/arm64/boot/dts,
#                                     without .dtb). Use mediatek/mt6797-evb for toolchain tests.
#   DTB_PAD=0x10000                   bytes of padding added to the appended DTB
#   TOOLCHAIN=gcc|llvm                gcc -> CROSS_COMPILE=aarch64-linux-gnu-, llvm -> LLVM=1
#   KSRC=linux                        kernel source tree
#   KBUILD_OUT=out/linux-build        kbuild O= directory
#   JOBS=$(nproc)
#   NO_CONFIG=1                       skip (re)generating .config
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# The same build identity on every machine, and no home directory in the image (the Rust core
# library carries its source paths in panic messages)
export KBUILD_BUILD_USER=nikel KBUILD_BUILD_HOST=build
export KRUSTFLAGS="${KRUSTFLAGS:-} --remap-path-prefix=$HOME=/build"
KSRC=${KSRC:-$ROOT/linux}
OUT=${OUT:-$ROOT/out}
KBUILD_OUT=${KBUILD_OUT:-$OUT/linux-build}
DTB=${DTB:-mediatek/mt6797-xiaomi-nikel}
DTB_PAD=${DTB_PAD:-0x10000}
TOOLCHAIN=${TOOLCHAIN:-gcc}
JOBS=${JOBS:-$(nproc)}
FRAGMENT=${FRAGMENT:-$ROOT/config/nikel.config}

MAKE_ARGS=(-C "$KSRC" O="$KBUILD_OUT" ARCH=arm64 -j"$JOBS")
case "$TOOLCHAIN" in
gcc)
	MAKE_ARGS+=(CROSS_COMPILE=aarch64-linux-gnu-)
	command -v ccache >/dev/null && MAKE_ARGS+=(CC="ccache aarch64-linux-gnu-gcc")
	;;
llvm)
	MAKE_ARGS+=(LLVM=1)
	command -v ccache >/dev/null && MAKE_ARGS+=(CC="ccache clang")
	;;
*)
	echo "TOOLCHAIN must be gcc or llvm" >&2
	exit 1
	;;
esac

mkdir -p "$KBUILD_OUT"

if [[ -z ${NO_CONFIG:-} ]]; then
	make "${MAKE_ARGS[@]}" defconfig
	if [[ -s $FRAGMENT ]]; then
		# merge_config.sh needs to run from the source tree; -O sets the output dir.
		(cd "$KSRC" && ARCH=arm64 scripts/kconfig/merge_config.sh -m \
			-O "$KBUILD_OUT" "$KBUILD_OUT/.config" "$FRAGMENT")
		make "${MAKE_ARGS[@]}" olddefconfig
		# merge_config.sh -m skips its own check; fail if Kconfig overrode anything.
		bad=0
		while IFS= read -r line; do
			sym=${line%%=*}
			if ! grep -qxF "$line" "$KBUILD_OUT/.config"; then
				echo "nikel.config: requested '$line', got '$(grep -E "^$sym=|^# $sym is not set" "$KBUILD_OUT/.config" || echo unset)'" >&2
				bad=1
			fi
		done < <(grep -E '^CONFIG_[A-Za-z0-9_]+=' "$FRAGMENT")
		# "# CONFIG_FOO is not set" lines: FOO must end up neither =y nor =m.
		while IFS= read -r sym; do
			if grep -qE "^$sym=[ym]$" "$KBUILD_OUT/.config"; then
				echo "nikel.config: requested '$sym' off, got '$(grep -E "^$sym=" "$KBUILD_OUT/.config")'" >&2
				bad=1
			fi
		done < <(sed -nE 's/^# (CONFIG_[A-Za-z0-9_]+) is not set$/\1/p' "$FRAGMENT")
		[[ $bad -eq 0 ]] || { echo "fix config/nikel.config (dependency not met?)" >&2; exit 1; }
	fi
fi

if [[ $# -gt 0 ]]; then
	make "${MAKE_ARGS[@]}" "$@"
	exit 0
fi

# The DTB is also linked into the kernel (built-in DTB); building both targets
# in one parallel make invocation races on the .dtb, so build it first.
make "${MAKE_ARGS[@]}" "$DTB.dtb"
make "${MAKE_ARGS[@]}" Image.gz

BOOT=$KBUILD_OUT/arch/arm64/boot
DTB_FILE=$BOOT/dts/$DTB.dtb
cp "$BOOT/Image.gz" "$OUT/Image.gz"
cp "$DTB_FILE" "$OUT/$(basename "$DTB").dtb"

# LK edits the appended DTB in place (/memory, /reserved-memory, /chosen bootargs,
# initrd, atag,* properties) and bails out with "fdt buff overflow" when it runs
# out of room, so the appended copy gets free space. See HARDWARE.md.
APPEND_DTB=$OUT/$(basename "$DTB")-lk.dtb
dtc -q -I dtb -O dtb -p "$((DTB_PAD))" -o "$APPEND_DTB" "$DTB_FILE"
cat "$BOOT/Image.gz" "$APPEND_DTB" > "$OUT/Image.gz-dtb"

echo
echo "Kernel: $(make -s "${MAKE_ARGS[@]}" kernelrelease)"
ls -l "$OUT/Image.gz" "$OUT/$(basename "$DTB").dtb" "$APPEND_DTB" "$OUT/Image.gz-dtb"
