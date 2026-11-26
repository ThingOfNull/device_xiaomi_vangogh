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

# [mainline-73] Primary audio HAL for the upstream "ZoomVangogh" ASoC card.
# The vendor 4.19 QTI audio.primary.lito knows nothing about the upstream
# q6asm/q6routing controls, so it is replaced by a tinyalsa HAL derived from
# device/linaro/dragonboard/audio.  libhardware resolves
# audio.primary.<ro.hardware.audio.primary> before audio.primary.lito, so the
# vendor blob stays on the partition but is never selected.
PRODUCT_PACKAGES += \
    audio_primary_vangogh \
    libaudioroute

PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.audio.primary=vangogh

# Boot animation
TARGET_SCREEN_HEIGHT := 2400
TARGET_SCREEN_WIDTH := 1080

# Camera
PRODUCT_PACKAGES += \
    libMegviiFacepp-0.5.2 \
    libmegface

# [mainline-73] Camera HAL: libcamera (upstream v0.6.0) + software ISP on the
# upstream CAMSS/V4L2 stack, replacing the crashing vendor CamX provider
# (ADR-001).  The CamX blobs stay on the vendor partition; only the HAL
# selection changes:
#   - the legacy HIDL provider impl loads hw_get_module("camera") ->
#     camera.<ro.hardware.camera>.so
#   - libcamera's Android mm backend allocates its internal buffers through
#     gralloc0 -> gralloc.<ro.hardware.gralloc>.so (minigbm, same driver as
#     the AIDL allocator/mapper used by the display stack).
# The vendor rc leaves vendor.camera-provider-2-4 disabled; camera-libcamera.rc
# starts it explicitly.
PRODUCT_PACKAGES += \
    libcamera \
    libcamera-base \
    camera.libcamera_hal \
    ipa_soft_simple \
    cam \
    libcamera_camera_hal_yaml \
    libcamera_ipa_soft_simple_yaml \
    gralloc.minigbm

PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.camera=libcamera_hal \
    ro.hardware.gralloc=minigbm

PRODUCT_COPY_FILES += \
    device/xiaomi/vangogh/camera/init/camera-libcamera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/camera-libcamera.rc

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

# ---------------------------------------------------------------------------
# [mainline-73] Mainline 7.3 kernel adaptation (the former vendor.img debugfs
# injection chain, now built from source). See ADAPTATION.md.
# ---------------------------------------------------------------------------
VANGOGH_73_DIR := $(LOCAL_PATH)/mainline-73

# 7.3 kernel modules -> /vendor/lib/modules/7.3 (vgmodem.sh insmods from here).
# Modules are not published with this tree: build them from the
# kernel_xiaomi_sm7250 mainline-7.3-debug branch (arch/arm64/configs/
# vangogh_defconfig) and put the *.ko under VANGOGH_73_KERNEL_MODULES_DIR
# (default $(VANGOGH_73_DIR)/modules). See ADAPTATION.md "7.3 kernel and modules".
VANGOGH_73_KERNEL_MODULES_DIR ?= $(VANGOGH_73_DIR)/modules
VANGOGH_73_MODULES := \
    adsprpc_legacy ath10k_core ath10k_snoc ath bluetooth btbcm btqca cfg80211 \
    ecc ecdh_generic goodix_fp hci_uart ipa kpp libarc4 mac80211 rfkill rmnet wlan \
    q6voice-common q6mvm q6cvs q6cvp q6voice q6voice-dai \
    system_heap cma_heap \
    mc videodev videobuf2-common videobuf2-memops videobuf2-v4l2 \
    videobuf2-dma-sg v4l2-async v4l2-fwnode v4l2-cci i2c-qcom-cci \
    camcc-sm7250 qcom-pm8008 qcom-pm8008-regulator ov8856 ov16a1q qcom-camss

# Camera modules (ADR-040): loaded at boot by vgmodem.sh before the libcamera
# HAL probes /dev/media0.  ov48b2q is disabled in the DT (never ACKs on CCI0).

# Copy the *.ko only when present in the module directory; warn explicitly when
# they are missing so the build does not fail later on implicitly missing files.
ifeq ($(wildcard $(VANGOGH_73_KERNEL_MODULES_DIR)/*.ko),)
$(warning vangogh: 7.3 kernel modules not found in $(VANGOGH_73_KERNEL_MODULES_DIR). Build them from android_kernel_xiaomi_sm7250 (mainline-7.3-debug, vangogh_defconfig) and point VANGOGH_73_KERNEL_MODULES_DIR at the output, otherwise the device will miss required modules.)
else
PRODUCT_COPY_FILES += \
    $(foreach m,$(VANGOGH_73_MODULES),$(VANGOGH_73_KERNEL_MODULES_DIR)/$(m).ko:$(TARGET_COPY_OUT_VENDOR)/lib/modules/7.3/$(m).ko)
endif

# WCN3990 WiFi/BT firmware and modem/QMI userspace.
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/firmware/ath10k/WCN3990/hw1.0/board-2.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/WCN3990/hw1.0/board-2.bin \
    $(VANGOGH_73_DIR)/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin \
    $(VANGOGH_73_DIR)/firmware/qca/crbtfw32.tlv:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/crbtfw32.tlv \
    $(VANGOGH_73_DIR)/firmware/qca/crnv32.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/crnv32.bin \
    $(VANGOGH_73_DIR)/bin/vgmodem.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgmodem.sh \
    $(VANGOGH_73_DIR)/bin/vg-rmtfs:$(TARGET_COPY_OUT_VENDOR)/bin/vg-rmtfs \
    $(VANGOGH_73_DIR)/bin/vg-tqftpserv:$(TARGET_COPY_OUT_VENDOR)/bin/vg-tqftpserv \
    $(VANGOGH_73_DIR)/init/vgmodem.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgmodem.rc

# 7.3 bring-up essentials: console shell and adb gadget.
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/bin/vghb.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vghb.sh \
    $(VANGOGH_73_DIR)/bin/vgsh.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgsh.sh \
    $(VANGOGH_73_DIR)/bin/vgserial.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgserial.sh \
    $(VANGOGH_73_DIR)/bin/vg-vulkan-probe:$(TARGET_COPY_OUT_VENDOR)/bin/vg-vulkan-probe \
    $(VANGOGH_73_DIR)/init/vghb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vghb.rc \
    $(VANGOGH_73_DIR)/init/vgsh.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgsh.rc \
    $(VANGOGH_73_DIR)/init/vgserial.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgserial.rc

# Vendor HAL rc overrides: the wifi HAL waits for wlan0 to come up before
# vgmodem.sh starts it; the QTI BT HAL competes with the 7.3 kernel HCI stack for
# the same UART, so it must stay disabled.
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/android.hardware.wifi-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.wifi-service.rc \
    $(VANGOGH_73_DIR)/init/android.hardware.bluetooth@1.0-service-qti.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.bluetooth@1.0-service-qti.rc

# These vendor services do not work on 7.3 (missing libraries / missing 4.19
# proprietary kernel interfaces), so their rc is set to disabled to stop the
# crash/restart loop. The matching blob lines are prefixed with '-' in
# sm7250-common/proprietary-files.txt and the copy lines are removed from
# vendor/xiaomi/sm7250-common/sm7250-common-vendor.mk. See TECH_DEBT.md for the
# rationale and restore conditions.
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/cnd.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/cnd.rc \
    $(VANGOGH_73_DIR)/init/feature_enabler_client.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/feature_enabler_client.rc \
    $(VANGOGH_73_DIR)/init/vendor.display.color@1.0-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.display.color@1.0-service.rc \
    $(VANGOGH_73_DIR)/init/vendor.qti.adsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.adsprpc-service.rc \
    $(VANGOGH_73_DIR)/init/vendor.qti.cdsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.cdsprpc-service.rc

# Ramdisk items unique to the H2 ramdisk (diffed against the stock ramdisk):
#  - adb_debug.prop + force_debuggable: required for adb debugging / keyless
#    authorization and needed throughout 7.3 bring-up;
#  - lib/firmware/qcom/a620_zap.*, a650_gmu.bin, a650_sqe.fw: 7.3 mainline GPU
#    (GMU/ZAP/SQE) firmware, loaded by the kernel from the initramfs
#    /lib/firmware/qcom (not present in vendor/firmware_mnt).
# The Lineage ramdisk's init/fstab/avb key are byte-identical to H2, so nothing
# needs to be migrated.
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/ramdisk/adb_debug.prop:$(TARGET_COPY_OUT_RAMDISK)/adb_debug.prop \
    $(VANGOGH_73_DIR)/ramdisk/force_debuggable:$(TARGET_COPY_OUT_RAMDISK)/force_debuggable \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b00:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b00 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b01:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b01 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b02:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b02 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.mdt:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.mdt \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a650_gmu.bin:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a650_gmu.bin \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a650_sqe.fw:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a650_sqe.fw

# turnip Vulkan ICD (the vulkan.freedreno module itself is built from source,
# see PRODUCT_PACKAGES below).
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/vulkan/freedreno_icd.aarch64.json:$(TARGET_COPY_OUT_VENDOR)/etc/vulkan/icd.d/freedreno_icd.aarch64.json

# QTI gralloc/mapper stack. These libraries depend on libgralloc.qti, which this
# tree's hardware/qcom/sm7250/display does not define, so they cannot be built
# from source and are shipped as binaries (see SOURCE-MIGRATION-73.md for sha256).
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/android.hardware.graphics.mapper@3.0-impl-qti-display.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/android.hardware.graphics.mapper@3.0-impl-qti-display.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/android.hardware.graphics.mapper@4.0-impl-qti-display.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/android.hardware.graphics.mapper@4.0-impl-qti-display.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/gralloc.qcom.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/gralloc.qcom.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgralloccore.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgralloccore.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgralloc.qti.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgralloc.qti.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgrallocutils.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgrallocutils.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libqdMetaData.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libqdMetaData.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/vendor.qti.hardware.display.mapperextensions@1.1.so:$(TARGET_COPY_OUT_VENDOR)/lib64/vendor.qti.hardware.display.mapperextensions@1.1.so

# This VINTF fragment cannot go through PRODUCT_COPY_FILES (the build errors
# out), so it is installed by the vintf_fragment module in mainline-73/Android.bp
# into /vendor/etc/vintf/manifest/.
PRODUCT_PACKAGES += \
    android.hardware.graphics.mapper-impl-qti-display.xml
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)

# 7.3 graphics stack: drm_hwc composer3 + minigbm AIDL allocator/mapper + turnip
# (the turnip patches are already in the external/mesa3d sources).
PRODUCT_PACKAGES += \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm \
    vulkan.freedreno

# qcrild/qcrild2/netmgrd are missing libraries: they are built and installed
# from source modules in this tree instead of being copied from the 4.19 vendor.
PRODUCT_PACKAGES += \
    libqservice \
    librmnetctl

# On 7.3 these HALs have no driver / crash-loop, so they are removed from
# PRODUCT_PACKAGES: the GNSS XML in
# vendor/xiaomi/sm7250-common/sm7250-common-vendor.mk (the binary itself still
# comes from the vendor blob), and the lineage health / livedisplay services in
# sm7250-common/lito.mk.
# Note: the inherit marker in PRODUCT_PACKAGES is only expanded at the
# import-nodes stage, so filtering it out in this file has no effect; the source
# files above must be edited instead.
