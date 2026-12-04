# device/xiaomi/nikel

LineageOS device configuration for the Xiaomi Redmi Note 4 MediaTek ("nikel", MT6797) on a
mainline kernel, built on LineageOS's `device/mainline/common`.

- `scripts/android-sync.sh` copies this directory into the LineageOS tree with the prebuilt
  kernel and modules, and applies the patches in `android/patches/`. The Android build does
  not build a kernel.
- `NIKEL_STORAGE=emmc` in the environment of the sync and of the build selects the
  installation on the phone's own storage: Android's `super` in the stock `system` partition,
  `para` as misc, `metadata`, `userdata`.
- Firmware is not part of the build. The drivers load it from the store in `cust`, and the
  Wi-Fi calibration and addresses from the phone's `nvdata`, both mounted read-only
  (`init/init.nikel.rc`, `init/ueventd.mt6797.rc`).

Build, in the LineageOS build environment:

    export NIKEL_STORAGE=emmc
    source build/envsetup.sh && breakfast nikel userdebug
    m ramdisk recoveryimage vendorimage systemimage systemextimage productimage superimage_empty
