# SPDX-License-Identifier: Apache-2.0
DEVICE_PATH := device/xiaomi/nikel

# device/mainline/common options: no debug console on the display, no on-screen keyboard
TARGET_CONSOLE_AS_ROOT := false
TARGET_ENABLE_FBKEYBOARD := false

# Panfrost (Mali-T880) through Mesa; no Vulkan driver for this GPU
TARGET_GRAPHICS := mesa
TARGET_GRAPHICS_VULKAN := none
TARGET_GRAPHICS_COMPOSER_HAL := drm_hwcomposer
# Buffers through minigbm's Mesa backend: it knows Panfrost as a GPU with a separate display
# controller, finds the display node itself and gives up DRM master for the composer.
TARGET_GRAPHICS_ALLOCATOR_HAL := minigbm-upstream
TARGET_MINIGBM_PLATFORM := gbm_mesa

# Suspend: deep, through the stock SPM firmware (nikel_spm_suspend.ko, armed by init.nikel.rc;
# mem_sleep_default=deep in the kernel's bootargs)
TARGET_SUPPORTS_SUSPEND := true

# Power HAL: libperfmgr with power/powerhint.json (boosts, double tap to wake)
TARGET_POWER_HAL := perfmgr-lineage

# IR LED (gpio-ir-tx, /dev/lirc0)
TARGET_HAS_IR := true

include device/mainline/common/optional/options.mk
$(call inherit-product, device/mainline/common/mainline_common.mk)

# NT35532 panel, 1080x1920 at 5.5"
TARGET_SCREEN_WIDTH := 1080
TARGET_SCREEN_HEIGHT := 1920

# 3 GB of RAM
$(call inherit-product, frameworks/native/build/phone-xhdpi-2048-dalvik-heap.mk)

# Android's partitions are logical volumes in "super" on the microSD card
PRODUCT_USE_DYNAMIC_PARTITIONS := true
PRODUCT_BUILD_BOOT_IMAGE := true

# The same name on the device for both: the kernel command line says fstab_suffix=nikel
ifeq ($(NIKEL_STORAGE),emmc)
NIKEL_FSTAB := $(DEVICE_PATH)/fstab/fstab.nikel.emmc
else
NIKEL_FSTAB := $(DEVICE_PATH)/fstab/fstab.nikel
endif

PRODUCT_COPY_FILES += \
    $(NIKEL_FSTAB):$(TARGET_COPY_OUT_RAMDISK)/fstab.nikel \
    $(NIKEL_FSTAB):$(TARGET_COPY_OUT_VENDOR)/etc/fstab.nikel

$(call inherit-product, $(SRC_TARGET_DIR)/product/emulated_storage.mk)

# use_memfd.rc: v7.4 has no ashmem, and libcutils only uses memfd for everything when told to
PRODUCT_PACKAGES += \
    init.nikel.rc \
    init.recovery.nikel.rc \
    ueventd.mt6797.rc \
    nikel-touch-link.sh \
    use_memfd.rc \
    NikelFrameworksOverlay \
    NikelLineageSdkOverlay

# What a phone is, as far as the framework is concerned: home screen, app widgets, secure lock
# screen, touchscreen and so on. AOSP only installs this list with the telephony product
# (full_base_telephony.mk), which this phone does not use (no modem). Without it the launcher
# crashes on the missing widget service and no PIN or pattern can be set.
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/handheld_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/handheld_core_hardware.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

# Sensors beyond the handheld list's accelerometer and compass
PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/sensors/sensors.conf:$(TARGET_COPY_OUT_VENDOR)/etc/sensors/sensors.conf \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml

# Cameras: our copy of the V4L2 camera provider (camera/README.md) on the kernel's two YUYV nodes
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-V1-nikel-service \
    nikel_camera_config.xml \
    Aperture
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash-autofocus.xml

# Firmware is not part of the build: the drivers get it from the store in cust and from the
# phone's nvdata (init/init.nikel.rc, init/ueventd.mt6797.rc). A development build can bake it in instead:
# NIKEL_BAKE=1 scripts/android-sync.sh fills firmware/ and nvram/ in the LineageOS tree's copy.
PRODUCT_COPY_FILES += \
    $(foreach f,$(wildcard $(DEVICE_PATH)/firmware/* $(DEVICE_PATH)/nvram/*),$(f):$(TARGET_COPY_OUT_VENDOR)/firmware/$(notdir $(f)))

# Audio: our own UCM profile for the card (alsa-lib looks it up by the driver name,
# conf.d/mt6797-mt6351/mt6797-mt6351.conf); the mainline audio HAL takes devices and mixer
# sequences from it
PRODUCT_COPY_FILES += \
    $(foreach f,mt6797-mt6351.conf HiFi.conf,$(DEVICE_PATH)/audio/ucm2/conf.d/mt6797-mt6351/$(f):$(TARGET_COPY_OUT_VENDOR)/etc/alsa/ucm2/conf.d/mt6797-mt6351/$(f))

PRODUCT_COPY_FILES += \
    $(DEVICE_PATH)/keylayout/Goodix_Capacitive_TouchScreen.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/Goodix_Capacitive_TouchScreen.kl \
    $(DEVICE_PATH)/keylayout/Goodix_Capacitive_TouchScreen.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/FocalTech_FT5x46_Touchscreen.kl \
    $(DEVICE_PATH)/keylayout/Goodix_Capacitive_TouchScreen.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/Atmel_maXTouch_Touchscreen.kl

# A mainline kernel is not one of the kernels the compatibility matrix lists
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false
TARGET_FOLLOWS_LATEST_SHIPPING_API_LEVEL := true
TARGET_FOLLOWS_LATEST_VINTF_TARGET_LEVEL := true

PRODUCT_SOONG_NAMESPACES += \
    $(DEVICE_PATH) \
    kernel/mainline/configs

# Optional inline MindTheGapps (vendor/gapps kept strictly outside public repos)
ifeq ($(WITH_GAPPS),true)
$(call inherit-product, vendor/gapps/arm64/arm64-vendor.mk)
endif
