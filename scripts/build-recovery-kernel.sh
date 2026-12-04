#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Slim kernel for an Android recovery: config/nikel.config + config/nikel-recovery.config,
# built in its own tree (out/linux-recovery) so that the normal build stays untouched.
# From nikel.config everything built as a module is left out (the recovery kernel has none), and
# so is every symbol the recovery fragment names itself. Result: out/recovery/Image.gz-dtb.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
# The Rust binder needs a rustup toolchain with rust-src, and bindgen: both live in ~/.cargo/bin
# (rustup component add rust-src; cargo install --locked bindgen-cli). The distribution's rustc
# in /usr/bin has no library sources, so ours has to come first.
[ -x "$HOME/.cargo/bin/rustc" ] && export PATH="$HOME/.cargo/bin:$PATH"
# NIKEL_STORAGE=emmc: the recovery and installer of an eMMC installation (write guard: also
# the image partitions); the result goes to out/recovery-emmc.
case ${NIKEL_STORAGE:-sd} in
sd) RO=$ROOT/out/recovery; DTB_DEF=mediatek/mt6797-xiaomi-nikel-noemmc ;;
emmc) RO=$ROOT/out/recovery-emmc; DTB_DEF=mediatek/mt6797-xiaomi-nikel-recovery-emmc ;;
*) echo "NIKEL_STORAGE must be sd or emmc" >&2; exit 1 ;;
esac
mkdir -p "$RO"
F="$RO/fragment.config"
syms=$(sed -nE 's/^(# )?(CONFIG_[A-Za-z0-9_]+)[= ].*/\2/p' "$ROOT/config/nikel-recovery.config" | sort -u)
grep -vE '=m$' "$ROOT/config/nikel.config" | grep -vwFf <(echo "$syms") > "$F" || true
cat "$ROOT/config/nikel-recovery.config" >> "$F"
DTB=${DTB:-$DTB_DEF}
sed -i "s|^CONFIG_BUILTIN_DTB_NAME=.*|CONFIG_BUILTIN_DTB_NAME=\"$DTB\"|" "$F"
# Rust code needs the C side built by clang as well: with GCC the bindings (generated through
# libclang) do not match the kernel's structure layouts, and the binder driver faults on its
# first open (seen 2026-11-19: alignment fault in mmgrab() from rust_binder_open()).
TOOLCHAIN=${TOOLCHAIN:-llvm} \
DTB="$DTB" \
OUT="$RO" KBUILD_OUT="$ROOT/out/linux-recovery" FRAGMENT="$F" \
	"$ROOT/scripts/build-kernel.sh" "$@"
