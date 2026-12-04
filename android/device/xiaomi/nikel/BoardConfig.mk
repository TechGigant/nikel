# SPDX-License-Identifier: Apache-2.0
DEVICE_PATH := device/xiaomi/nikel

# The kernel is one image with a few out-of-tree modules beside it, not a GKI pair
TARGET_KERNEL_MIXED_MODE := false
TARGET_USES_VULKAN := false

# Kernel: prebuilt (scripts/build-android-kernel.sh; scripts/android-sync.sh
# puts it here). Image.gz with the device tree appended, which is the only form LK loads. The
# recovery is packed with its own slim kernel by scripts/mk-lineage-recovery.sh.
# Set before the common layer is included: its prebuilt_kernel/board.mk decides at include time
# whether to take the modules lying beside the kernel (it took none when this came later).
TARGET_FORCE_PREBUILT_KERNEL := true
TARGET_PREBUILT_KERNEL := $(DEVICE_PATH)/prebuilt/Image.gz-dtb
BOARD_KERNEL_IMAGE_NAME := Image.gz-dtb

include device/mainline/common/BoardConfigMainlineCommon.mk

# MT6797: 4+4 Cortex-A53 and two Cortex-A72
TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-a
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_VARIANT := cortex-a53

TARGET_BOARD_PLATFORM := mt6797
TARGET_BOOTLOADER_BOARD_NAME := nikel
TARGET_NO_BOOTLOADER := true
AB_OTA_UPDATER := false

# Boot image as the stock LK expects it: header v0, 2048-byte pages, these load addresses
# (HARDWARE.md). LK refuses an image whose command line does not start
# with the "bootopt" word.
BOARD_BOOT_HEADER_VERSION := 0
BOARD_KERNEL_BASE := 0x40000000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_MKBOOTIMG_ARGS += \
    --header_version $(BOARD_BOOT_HEADER_VERSION) \
    --kernel_offset 0x00080000 \
    --ramdisk_offset 0x05000000 \
    --second_offset 0x00f00000 \
    --tags_offset 0x04000000

# binder.impl is dropped: v7.4 has only the Rust binder and no such parameter.
# boot_devices: the SD card's controller, so that by-name links exist for the card only.
# fstab_suffix, not hardware: LK puts its own androidboot.hardware=mt6797 in front of our
# parameters and Android takes the first one (seen: ro.boot.hardware=mt6797).
# SELinux permissive: there is no device policy yet.
# verifiedbootstate: the bootloader is unlocked but LK does not say so; without it fastbootd
# reports the device as locked.
# loglevel=4: init's messages and the SELinux denials of a permissive boot (hundreds) stay in
# the log but are not drawn on the framebuffer console, which costs milliseconds per line; with
# them apexd timed out waiting for one of its device nodes (second boot, 2026-11-19).
# maxcpus=10 overrides LK's maxcpus=5: all ten cores, the A72 pair included (the UI thread
# needs them; without, the launcher misses every fifth frame). The recovery is packed with
# maxcpus=8 again (scripts/mk-lineage-recovery.sh). cpuidle states reset this SoC.
# NOTE: the images we boot carry only bootopt= in their header (a long header overruns LK's
# buffer, and from a partition LK passes just 99 characters of it). The parameters that take
# effect are the same list as the bootargs of the kernel's device tree
# (mt6797-xiaomi-nikel-android.dts): keep the two in step.
# Where the system lives: "sd" (the microSD card, the development set-up so far) or "emmc"
# (the phone's own storage, the release). Set
# NIKEL_STORAGE in the environment of the build; it also selects the fstab (device.mk) and has
# to match the device tree built into the kernel (-android.dts or -android-emmc.dts).
NIKEL_STORAGE ?= sd
ifeq ($(NIKEL_STORAGE),emmc)
# The stock partition table is kept: Android's dynamic partitions live in the 3 GiB "system"
# partition, hence super_partition.
NIKEL_STORAGE_CMDLINE := androidboot.boot_devices=11230000.mmc androidboot.super_partition=system
else ifeq ($(NIKEL_STORAGE),sd)
NIKEL_STORAGE_CMDLINE := androidboot.boot_devices=11240000.mmc
else
$(error NIKEL_STORAGE must be "sd" or "emmc")
endif

BOARD_KERNEL_CMDLINE := \
    bootopt=64S3,32N2,64N2 \
    $(filter-out binder.impl=%,$(MAINLINE_COMMON_KERNEL_PARAMS)) \
    $(MAINLINE_COMMON_ANDROIDBOOT_PARAMS) \
    $(NIKEL_STORAGE_CMDLINE) \
    androidboot.fstab_suffix=nikel \
    androidboot.selinux=permissive \
    androidboot.verifiedbootstate=orange \
    console=tty0 loglevel=4 \
    maxcpus=10 \
    cpuidle.off=1 \
    mem_sleep_default=deep

# The vendor Wi-Fi/Bluetooth stack as out-of-tree modules (vendor-modules-gpl/,
# built by scripts/build-android-modules.sh for exactly this kernel; android-sync.sh puts them
# beside the kernel, and the common layer takes every .ko there into /vendor/lib/modules).
# Load order = dependency order: BTIF (UART-like link to the chip), WMT (chip power, firmware,
# /dev/wmtWifi, /dev/stpbt), Wi-Fi, Bluetooth HCI (hci0).
BOARD_VENDOR_KERNEL_MODULES_LOAD := \
    mtk_btif.ko \
    mtk_wmt.ko \
    wlan_gen3.ko \
    btmtk_stp.ko \
    nikel_spm_suspend.ko

# Recovery. The 16 MiB of the eMMC's recovery partition are not the limit while it is
# RAM-booted; LK allows 16 MiB for the ramdisk alone.
TARGET_NO_RECOVERY := false
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888
ifeq ($(NIKEL_STORAGE),emmc)
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/fstab/fstab.nikel.emmc
else
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/fstab/fstab.nikel
endif
# Without a density the recovery is built with the mdpi font and images
TARGET_SCREEN_DENSITY := 480
BOARD_RECOVERYIMAGE_PARTITION_SIZE := 33554432
BOARD_BOOTIMAGE_PARTITION_SIZE := 33554432

# Partitions on the microSD card: super 6 GiB, metadata 16 MiB, userdata, and misc (the last
# megabyte before the backup partition table, 1031680 bytes)
BOARD_USES_METADATA_PARTITION := true
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := f2fs
TARGET_COPY_OUT_VENDOR := vendor
TARGET_COPY_OUT_PRODUCT := product
TARGET_COPY_OUT_SYSTEM_EXT := system_ext

ifeq ($(NIKEL_STORAGE),emmc)
# Stock "system" partition: 3221225472 bytes; 4 MiB less for the group (metadata, alignment)
BOARD_SUPER_PARTITION_SIZE := 3221225472
BOARD_SUPER_PARTITION_METADATA_DEVICE := system
BOARD_SUPER_PARTITION_BLOCK_DEVICES := system
BOARD_SUPER_PARTITION_SYSTEM_DEVICE_SIZE := 3221225472
BOARD_NIKEL_DYNAMIC_PARTITIONS_SIZE := 3217031168
BOARD_CACHEIMAGE_PARTITION_SIZE := 452984832
BOARD_CACHEIMAGE_FILE_SYSTEM_TYPE := ext4
else
BOARD_SUPER_PARTITION_SIZE := 6442450944
BOARD_NIKEL_DYNAMIC_PARTITIONS_SIZE := 6438256640
endif
BOARD_SUPER_PARTITION_GROUPS := nikel_dynamic_partitions
BOARD_NIKEL_DYNAMIC_PARTITIONS_PARTITION_LIST := system system_ext product vendor
$(foreach p, SYSTEM SYSTEM_EXT PRODUCT VENDOR, \
    $(eval BOARD_$(p)IMAGE_FILE_SYSTEM_TYPE := erofs))

# Mesa: the common layer selects no hardware driver by itself. Mali-T880 = Panfrost; PanVK
# does not support Midgard, so no Vulkan.
BOARD_MESA3D_GALLIUM_DRIVERS := panfrost
BOARD_MESA3D_VULKAN_DRIVERS :=

TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop

# The vendor patch level describes what the manufacturer last patched: here the firmware that is
# still stock (preloader, LK, ATF, TEE, connectivity firmware), from MIUI V10.2.1.0.MBFMIXM.
# The common layer would claim the platform's current level for it.
VENDOR_SECURITY_PATCH := 2018-08-01
