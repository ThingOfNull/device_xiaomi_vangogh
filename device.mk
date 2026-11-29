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
# [mainline-73] 7.3 主线内核适配（原 vendor-l23-wifi8..17 debugfs 注入链的源码化）。
# 每一项的原脚本/来源见 /mnt/i/Android/SOURCE-MIGRATION-73.md。
# ---------------------------------------------------------------------------
VANGOGH_73_DIR := $(LOCAL_PATH)/mainline-73

# 7.3 内核模块 -> /vendor/lib/modules/7.3（vgmodem.sh 按此路径 insmod）。
# 来源：/mnt/i/Android/out/claude-tools/{ipa.ko,wifi,bt/ko} + /root/vg-kmod
# （make-vendor-l23-wifi8.sh / wifi15）。
VANGOGH_73_MODULES := \
    adsprpc_legacy ath10k_core ath10k_snoc ath bluetooth btbcm btqca cfg80211 \
    ecc ecdh_generic goodix_fp hci_uart ipa kpp libarc4 mac80211 rfkill rmnet wlan \
    q6voice-common q6mvm q6cvs q6cvp q6voice q6voice-dai \
    system_heap cma_heap \
    mc videodev videobuf2-common videobuf2-memops videobuf2-v4l2 \
    videobuf2-dma-sg v4l2-async v4l2-fwnode v4l2-cci i2c-qcom-cci \
    camcc-sm7250 qcom-pm8008 qcom-pm8008-regulator ov8856 ov16a1q ov08a10 gc02m1 qcom-camss \
    led-class-flash leds-qcom-flash aw8624 nq-nci \
    rc-core spi-geni-qcom ir-spi snd-soc-qcom-elliptic

# Camera modules (ADR-040): loaded at boot by vgmodem.sh before the libcamera
# HAL probes /dev/media0.  ov48b2q is disabled in the DT (never ACKs on CCI0).

# WCN3990 WiFi/BT 固件与调制解调器/QMI 用户态（make-vendor-l23-wifi8.sh）。
PRODUCT_COPY_FILES += \
    $(foreach m,$(VANGOGH_73_MODULES),$(VANGOGH_73_DIR)/modules/$(m).ko:$(TARGET_COPY_OUT_VENDOR)/lib/modules/7.3/$(m).ko) \
    $(VANGOGH_73_DIR)/firmware/ath10k/WCN3990/hw1.0/board-2.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/WCN3990/hw1.0/board-2.bin \
    $(VANGOGH_73_DIR)/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath10k/WCN3990/hw1.0/firmware-5.bin \
    $(VANGOGH_73_DIR)/firmware/qca/crbtfw32.tlv:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/crbtfw32.tlv \
    $(VANGOGH_73_DIR)/firmware/qca/crnv32.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/crnv32.bin \
    $(VANGOGH_73_DIR)/bin/vgmodem.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgmodem.sh \
    $(VANGOGH_73_DIR)/bin/vg-rmtfs:$(TARGET_COPY_OUT_VENDOR)/bin/vg-rmtfs \
    $(VANGOGH_73_DIR)/bin/vg-tqftpserv:$(TARGET_COPY_OUT_VENDOR)/bin/vg-tqftpserv \
    $(VANGOGH_73_DIR)/init/vgmodem.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgmodem.rc

# 7.3 bring-up 生命线（make-vendor-l23-graft.sh）：beacon 解除、串口 shell、adb gadget。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/bin/vghb.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vghb.sh \
    $(VANGOGH_73_DIR)/bin/vgsh.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgsh.sh \
    $(VANGOGH_73_DIR)/bin/vgserial.sh:$(TARGET_COPY_OUT_VENDOR)/bin/vgserial.sh \
    $(VANGOGH_73_DIR)/bin/vg-vulkan-probe:$(TARGET_COPY_OUT_VENDOR)/bin/vg-vulkan-probe \
    $(VANGOGH_73_DIR)/init/vghb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vghb.rc \
    $(VANGOGH_73_DIR)/init/vgsh.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgsh.rc \
    $(VANGOGH_73_DIR)/init/vgserial.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vgserial.rc

# [IR 2026-11-27] /dev/lirc0 发射自检工具（与 AIDL IR 服务走同一条路径）。
PRODUCT_PACKAGES += \
    vg-ir-test

# 4.19 HAL rc 覆盖（make-vendor-l23-wifi8.sh）：wifi HAL 等 wlan0 就绪再由
# vgmodem.sh 启动；QTI BT HAL 与 7.3 内核 HCI 栈抢同一个 UART，必须禁掉。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/android.hardware.wifi-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.wifi-service.rc \
    $(VANGOGH_73_DIR)/init/android.hardware.bluetooth@1.0-service-qti.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/android.hardware.bluetooth@1.0-service-qti.rc

# [sensors-firststart 2026-11-28] sscrpcd / sensors.qti / sensors HAL 开机不自启，
# 由 vgmodem.sh 在 ADSP state=running 后首次 start（只 start，不 stop），
# 避免旧实例被重启时打断 DSP 侧 sensorspd 的半初始化（SNS_REG_INIT 断言复位）。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/zz-sensors-firststart.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/zz-sensors-firststart.rc

# 4.19 vendor 服务在 7.3 上无法工作（缺库/缺 4.19 专有内核接口），rc 置 disabled
# 以停止崩溃重启循环。对应 blob 行已在 sm7250-common/proprietary-files.txt 加 '-'
# 前缀，并从 vendor/xiaomi/sm7250-common/sm7250-common-vendor.mk 删除复制行。
# 理由与恢复条件见 TECH_DEBT.md。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/cnd.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/cnd.rc \
    $(VANGOGH_73_DIR)/init/feature_enabler_client.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/feature_enabler_client.rc \
    $(VANGOGH_73_DIR)/init/vendor.display.color@1.0-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.display.color@1.0-service.rc \
    $(VANGOGH_73_DIR)/init/vendor.qti.adsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.adsprpc-service.rc \
    $(VANGOGH_73_DIR)/init/vendor.qti.cdsprpc-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vendor.qti.cdsprpc-service.rc

# mainline-73 dmesg 修复：msm_irqbalance（定义在 /vendor/etc/init/hw/init.qcom.rc）在 7.3
# 上因缺 4.19 rq-stats 立即退出；init.qcom.sh 又 `start` 它且非 oneshot，init 每 5s 重启
# 形成崩溃循环。此处 rc 在 /vendor/etc/init/ 下（parse 顺序晚于 hw 导入）用 override 改成
# oneshot，单次启动后不再重启。见 TECH_DEBT.md。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/init/msm_irqbalance.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/msm_irqbalance.rc \
    $(VANGOGH_73_DIR)/init/touchpanel-dt2w.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/touchpanel-dt2w.rc \
    $(VANGOGH_73_DIR)/sensors/lib64/hw/sensors.touchprox.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/sensors.touchprox.so \
    $(VANGOGH_73_DIR)/init/vg-ir.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/vg-ir.rc

# H2 ramdisk 独有项（对比 /root/vangogh-mainline-73/h2-ramdisk.cpio.gz 得出，
# 见 SOURCE-MIGRATION-73.md「ramdisk 差异」）：
#  - adb_debug.prop + force_debuggable：H2 起 adb 调试/无密码授权所依赖，7.3 bring-up 必需；
#  - lib/firmware/qcom/a620_zap.*、a650_gmu.bin、a650_sqe.fw：7.3 主线 GPU(GMU/ZAP/SQE)
#    固件，内核从 initramfs 的 /lib/firmware/qcom 加载（vendor/firmware_mnt 里没有）。
# Lineage 自带 ramdisk 的 init/fstab/avb key 与 H2 字节一致，无需迁移。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/ramdisk/adb_debug.prop:$(TARGET_COPY_OUT_RAMDISK)/adb_debug.prop \
    $(VANGOGH_73_DIR)/ramdisk/force_debuggable:$(TARGET_COPY_OUT_RAMDISK)/force_debuggable \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b00:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b00 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b01:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b01 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.b02:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.b02 \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a620_zap.mdt:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a620_zap.mdt \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a650_gmu.bin:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a650_gmu.bin \
    $(VANGOGH_73_DIR)/ramdisk/lib/firmware/qcom/a650_sqe.fw:$(TARGET_COPY_OUT_RAMDISK)/lib/firmware/qcom/a650_sqe.fw

# turnip Vulkan ICD（vulkan.freedreno 模块本身由源码构建，见下方 PRODUCT_PACKAGES）。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/vulkan/freedreno_icd.aarch64.json:$(TARGET_COPY_OUT_VENDOR)/etc/vulkan/icd.d/freedreno_icd.aarch64.json

# QTI gralloc/mapper 栈（make-vendor-l23-wifi14.sh）。这些库依赖
# libgralloc.qti，而本树 hardware/qcom/sm7250/display 没有该模块定义，
# 无法从源码构建，按二进制收入（sha256 见 SOURCE-MIGRATION-73.md）。
PRODUCT_COPY_FILES += \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/android.hardware.graphics.mapper@3.0-impl-qti-display.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/android.hardware.graphics.mapper@3.0-impl-qti-display.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/android.hardware.graphics.mapper@4.0-impl-qti-display.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/android.hardware.graphics.mapper@4.0-impl-qti-display.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/hw/gralloc.qcom.so:$(TARGET_COPY_OUT_VENDOR)/lib64/hw/gralloc.qcom.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgralloccore.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgralloccore.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgralloc.qti.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgralloc.qti.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libgrallocutils.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libgrallocutils.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/libqdMetaData.so:$(TARGET_COPY_OUT_VENDOR)/lib64/libqdMetaData.so \
    $(VANGOGH_73_DIR)/qti-mapper/lib64/vendor.qti.hardware.display.mapperextensions@1.1.so:$(TARGET_COPY_OUT_VENDOR)/lib64/vendor.qti.hardware.display.mapperextensions@1.1.so

# 同一 VINTF fragment 不能走 PRODUCT_COPY_FILES（构建直接报错），用
# mainline-73/Android.bp 里的 vintf_fragment 模块安装到
# /vendor/etc/vintf/manifest/（与 make-vendor-l23-wifi14.sh 的目标路径一致）。
PRODUCT_PACKAGES += \
    android.hardware.graphics.mapper-impl-qti-display.xml
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)

# 7.3 图形栈：drm_hwc composer3 + minigbm AIDL allocator/mapper + turnip
# （make-vendor-l23-graft.sh；wifi16/17 的 turnip 补丁已在 external/mesa3d 源码中）。
PRODUCT_PACKAGES += \
    android.hardware.composer.hwc3-service.drm \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm \
    vulkan.freedreno

# qcrild/qcrild2/netmgrd 缺库（make-vendor-l23-wifi12/13）：两者在本树均有源码
# 模块，改为编译安装，不再从 4.19 vendor 复制。
PRODUCT_PACKAGES += \
    libqservice \
    librmnetctl

# 7.3 下这些 HAL 无驱动/会崩溃循环（wifi9-12 注入链删除其 VINTF XML 并 disabled
# rc 的等价做法）：GNSS XML 在 vendor/xiaomi/sm7250-common/sm7250-common-vendor.mk
# 的 PRODUCT_PACKAGES 中移除（二进制仍由 vendor blob 提供）；lineage health /
# livedisplay 三个服务在 sm7250-common/lito.mk 中移除。
# 注意：PRODUCT_PACKAGES 里的 inherit 标记要到 import-nodes 阶段才展开，
# 在本文件 filter-out 无效，必须改上述源头文件。
