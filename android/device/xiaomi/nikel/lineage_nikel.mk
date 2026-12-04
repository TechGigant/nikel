# SPDX-License-Identifier: Apache-2.0
# 64-bit only: the kernel has no 32-bit compatibility layer worth carrying
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)
$(call inherit-product, vendor/lineage/config/common_mini_phone.mk)
$(call inherit-product, device/xiaomi/nikel/device.mk)

PRODUCT_NAME := lineage_nikel
PRODUCT_DEVICE := nikel
PRODUCT_BRAND := Xiaomi
PRODUCT_MANUFACTURER := Xiaomi
PRODUCT_MODEL := Redmi Note 4
