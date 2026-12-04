# Building

You need:

- Linux with clang/LLVM for arm64, `dtc`, `rsync`, `xz`, `modinfo`, `llvm-strip`; `ccache`
  and `zopfli` are used when present
- Rust for the kernel's binder driver: a rustup toolchain with `rust-src`, and `bindgen`.
  The author used rustc 1.99.1 and bindgen 0.73.2. The kernel must be built with clang, or
  the Rust bindings do not match and binder faults.
- the kernel source, checked out as `linux/` in this repository:
  `git clone -b nikel-7.4-rc5 https://github.com/TechGigant/linux-nikel linux`
- a LineageOS tree, branch `lineage-24.0`

Set `NIKEL_STORAGE=emmc` and `NIKEL_CONN=gpl` for every step, and `NIKEL_STORAGE=emmc` in the
environment of the Android build too. The defaults of both are development set-ups that are
not published.

## 1. Kernels

    NIKEL_STORAGE=emmc scripts/build-android-kernel.sh
    NIKEL_STORAGE=emmc scripts/build-recovery-kernel.sh

- The Android kernel: arm64 `defconfig`, then `config/nikel.config` (its modules built in),
  `config/nikel-recovery.config` and `config/nikel-android.config` laid over it. Build tree
  `out/linux-android`, result in `out/android-emmc/` (`Image.gz`, `Image.gz-dtb`). Device
  tree `mt6797-xiaomi-nikel-android-emmc`.
- The recovery kernel: `config/nikel.config` without its modules, then
  `config/nikel-recovery.config`. Build tree `out/linux-recovery`, result in
  `out/recovery-emmc/`. Device tree `mt6797-xiaomi-nikel-recovery-emmc`.
- `scripts/build-kernel.sh` does the work for both. It checks every line of the config
  fragment against the final `.config` and fails if Kconfig changed one.
- The device tree is linked into the kernel and used in place of the bootloader's.
- The bootloader unpacks at most 0x1C00000 bytes of kernel. The Android script stops above
  0x1B00000 and warns above 24 MiB.

Both kernels must have the same version string; `mk-release.sh` checks it.

## 2. Modules

    NIKEL_STORAGE=emmc NIKEL_CONN=gpl scripts/build-android-modules.sh

Builds against `out/linux-android` with clang, from a copy of the sources in
`out/android-modules/`:

- `mtk_btif.ko`, `mtk_wmt.ko`, `wlan_gen3.ko`, `btmtk_stp.ko` from `vendor-modules-gpl/`
- `nikel_spm_suspend.ko` from `local-modules/spm/`

Result: `out/android-emmc/modules-gpl/*.ko` and `modules.load`. The modules must be rebuilt
after every kernel change that alters the version string.

## 3. LineageOS

Set up a LineageOS `lineage-24.0` tree the usual way. Add these repositories of the LineageOS
organisation on GitHub in a local manifest, all at `lineage-24.0`:

| Path | Repository |
|---|---|
| `device/mainline/common` | `android_device_mainline_common` |
| `hardware/mainline/common` | `android_hardware_mainline_common` |
| `vendor/mainline` | `android_vendor_mainline` |
| `external/mesa` | `android_external_mesa` |
| `prebuilts/mesa-build-dep` | `android_prebuilts_mesa-build-dep` |
| `external/drm_hwcomposer-upstream` | `android_external_drm_hwcomposer-upstream` |
| `external/minigbm-upstream` | `android_external_minigbm-upstream` |
| `external/linux-firmware-mainline` | `android_external_linux-firmware-mainline` |
| `external/alsa-lib` | `android_external_alsa-lib` |
| `external/alsa-ucm-conf` | `android_external_alsa-ucm-conf` |
| `kernel/mainline/configs` | `android_kernel_mainline_configs` |
| `external/libdisplay-info-upstream` | `android_external_libdisplay-info-upstream` |

Copy the device configuration, the kernel and the modules into the tree:

    NIKEL_STORAGE=emmc NIKEL_CONN=gpl scripts/android-sync.sh <LineageOS tree>

This copies `android/device/xiaomi/nikel/` to `device/xiaomi/nikel/`, puts `Image.gz-dtb` and
the `.ko` files in its `prebuilt/`, and applies the patches in `android/patches/` to the
tree's own repositories where they are not applied yet. The Android
build does not build a kernel.

Then, in the LineageOS tree:

    source build/envsetup.sh
    breakfast nikel userdebug
    NIKEL_STORAGE=emmc m ramdisk recoveryimage vendorimage systemimage systemextimage productimage superimage_empty

Without keys of your own the build is signed with AOSP's public test keys. The released
images are signed with the author's keys, set up the way LineageOS documents it
(`vendor/lineage-priv/keys`). A phone running a build signed with one set needs its data
erased before it takes a build signed with another.

## 4. Release directory

    ANDROID_PRODUCT_OUT=<LineageOS tree>/out/target/product/nikel scripts/mk-release.sh

Writes `out/release/`:

| File | What |
|---|---|
| `kernel-boot.gz`, `kernel-recovery.gz` | the two kernels without a device tree behind them |
| `ramdisk-boot.img`, `ramdisk-recovery.img` | Android's first-stage ramdisk; the recovery ramdisk, recompressed with xz |
| `super_empty.img`, `system.img`, `system_ext.img`, `product.img`, `vendor.img` | Android |
| `KERNEL`, `SHA256SUMS` | kernel version; checksums the installer verifies |

The script refuses to go on if the two kernels differ in version, if the recovery kernel is
not the eMMC variant, if the modules in the vendor image are for another kernel, if firmware
is baked into the vendor image, or if the Android build was not made with
`NIKEL_STORAGE=emmc`.

This directory is the source release. It holds nothing of Xiaomi's or MediaTek's.

## 5. Complete package

    installer/nikel-install --rom <Xiaomi ROM> --release out/release --make-package nikel-<version>.zip

Takes the firmware and the stock device tree from the ROM, packs `boot.img`, `recovery.img`
and `cust.img`, and writes one archive with those, the Android images and the installer. The
archive contains Xiaomi's files.

The sideload zip is made from the unpacked package (needs `lpmake`, `lpdump` and `signapk`
from the LineageOS build's host tools, and Java):

    unzip nikel-<version>.zip
    scripts/mk-sideload-zip.sh nikel-<version> nikel-<version>-sideload.zip

`SIGN_KEY=<path>/releasekey` signs it with the build's own key; the default is the test key.

## Notes

- `android-sync.sh`, `mk-release.sh` and `mk-sideload-zip.sh` find the LineageOS tree through
  `LINEAGE_TREE` (default `../lineage-24/android/lineage`) or `ANDROID_PRODUCT_OUT`.
- The modules are tied to the kernel's version string, which `setlocalversion` derives from
  the git state of `linux/`. Rebuild them after every kernel change.
- No toolchain is pinned and the build is not bit-for-bit reproducible.
- The preview settings are in the sources: `WITH_ADB_INSECURE := true` in `lineage_nikel.mk`,
  `androidboot.selinux=permissive` in the kernel's device tree.
