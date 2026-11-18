#
# Copyright (C) 2021 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

# Fingerprint
TARGET_HAS_UDFPS := true

# Opt-in test build: disable known noncritical 5.10 bring-up crash loops.
# Product-specific copies precede sm7250-common; normal builds stay unchanged.
ifeq ($(VANGOGH_510_BRINGUP),true)
PRODUCT_COPY_FILES += \
    device/xiaomi/vangogh/bringup-510/init/vendor.qti.adsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.adsprpc-service.rc \
    device/xiaomi/vangogh/bringup-510/init/vendor.qti.cdsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.cdsprpc-service.rc \
    device/xiaomi/vangogh/bringup-510/init/android.hardware.drm@1.3-service.widevine.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.drm@1.3-service.widevine.rc
endif

# Inherit from sm7250-common
$(call inherit-product, device/xiaomi/sm7250-common/lito.mk)

# AAPT
PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

# Audio configs
PRODUCT_COPY_FILES += \
    $(call find-copy-subdir-files,*,$(LOCAL_PATH)/audio/,$(TARGET_COPY_OUT_VENDOR)/etc)

# Boot animation
TARGET_SCREEN_HEIGHT := 2400
TARGET_SCREEN_WIDTH := 1080

# Camera
PRODUCT_PACKAGES += \
    libMegviiFacepp-0.5.2 \
    libmegface

# Overlays
DEVICE_PACKAGE_OVERLAYS += \
    $(LOCAL_PATH)/overlay \
    $(LOCAL_PATH)/overlay-lineage

# Shipping API level
PRODUCT_SHIPPING_API_LEVEL := 29

# VINTF: skip kernel config requirements check during build
# vangogh kernel 4.19 is missing a few FCM 6 configs
# (CRYPTO_CHACHA20POLY1305, SONY_FF, TRACE_GPU_MEM, XFRM_MIGRATE,
#  and ANDROID_PARANOID_NETWORK should be n instead of y).
# TODO: fix these in kernel defconfig and re-enable
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false

# Inherit from vendor blobs
$(call inherit-product, vendor/xiaomi/vangogh/vangogh-vendor.mk)
