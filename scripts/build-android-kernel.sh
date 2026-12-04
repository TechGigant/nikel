#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Kernel for full Android: config/nikel.config with its modules built in, then
# config/nikel-recovery.config (trims, SELinux, Rust binder), then config/nikel-android.config;
# clang + Rust, in its own tree (out/linux-android). Result: out/android/Image.gz-dtb.
# The device tree is the Android variant: no eMMC controller. With NIKEL_STORAGE=emmc it is the
# variant for an installation on the eMMC (write guard: data partitions only), and the result
# goes to out/android-emmc.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
[ -x "$HOME/.cargo/bin/rustc" ] && export PATH="$HOME/.cargo/bin:$PATH"
STORAGE=${NIKEL_STORAGE:-sd}
case $STORAGE in
sd) OUT=$ROOT/out/android; DTB_DEF=mediatek/mt6797-xiaomi-nikel-android ;;
emmc) OUT=$ROOT/out/android-emmc; DTB_DEF=mediatek/mt6797-xiaomi-nikel-android-emmc ;;
*) echo "NIKEL_STORAGE must be sd or emmc" >&2; exit 1 ;;
esac
KB=$ROOT/out/linux-android
mkdir -p "$OUT"
F=$OUT/fragment.config
syms() { sed -nE 's/^(# )?(CONFIG_[A-Za-z0-9_]+)[= ].*/\2/p' "$1" | sort -u; }
# A later file wins: every symbol it names is dropped from the earlier ones, so that the
# per-line check in build-kernel.sh holds.
sed -E 's/=m$/=y/' "$ROOT/config/nikel.config" |
	grep -vwFf <(syms "$ROOT/config/nikel-recovery.config"; syms "$ROOT/config/nikel-android.config") > "$F" || true
grep -vwFf <(syms "$ROOT/config/nikel-android.config") "$ROOT/config/nikel-recovery.config" >> "$F"
cat "$ROOT/config/nikel-android.config" >> "$F"
DTB=${DTB:-$DTB_DEF}
# the tree linked into the kernel is the one LK's is replaced with
sed -i "s|^CONFIG_BUILTIN_DTB_NAME=.*|CONFIG_BUILTIN_DTB_NAME=\"$DTB\"|" "$F"
TOOLCHAIN=${TOOLCHAIN:-llvm} \
DTB="$DTB" \
OUT="$OUT" KBUILD_OUT="$KB" FRAGMENT="$F" \
	"$ROOT/scripts/build-kernel.sh" "$@"
[[ $# -gt 0 ]] && exit 0
img=$(stat -c %s "$KB/arch/arm64/boot/Image")
printf 'Image 0x%x (%d.%02d MiB)\n' "$img" $((img >> 20)) $(((img & 0xfffff) * 100 >> 20))
# 0x17fd008 boots through LK, 0x1c00008 does not; in between only the old Android port's
# 0x1aea008 is known to have booted.
(( img < 0x1800000 )) || echo "WARNING: Image above 24 MiB, the size proven with LK" >&2
(( img < 0x1b00000 )) || { echo "Image too large for LK" >&2; exit 1; }
