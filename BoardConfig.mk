#
# Copyright (C) 2021 The LineageOS Project
#
# SPDX-License-Identifier: Apache-2.0
#

# Inherit from sm7250-common
include device/xiaomi/sm7250-common/BoardConfigCommon.mk

DEVICE_PATH := device/xiaomi/vangogh

BUILD_BROKEN_DUP_RULES := true

# Display
TARGET_SCREEN_DENSITY := 440

# Init
# Migrated: TARGET_INIT_VENDOR_LIB → soong_config_set (lineage-23 deprecation)
$(call soong_config_set,libinit,vendor_init_lib,//$(DEVICE_PATH):init_xiaomi_vangogh)
TARGET_RECOVERY_DEVICE_MODULES := init_xiaomi_vangogh

# Properties
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop

# Actual hardware super partition size on vangogh is 0x220000000 (9126805504 B, 8.5 GiB),
# overriding sm7250-common's 13922271232 B default.
BOARD_SUPER_PARTITION_SIZE := 9126805504
BOARD_QTI_DYNAMIC_PARTITIONS_SIZE := 9122611200

# Clean 7.3 cmdline (no legacy 300s bring-up watchdog auto-reboot).
BOARD_KERNEL_CMDLINE := console=ttyMSM0,115200n8 panic=5 log_buf_len=4M androidboot.selinux=permissive androidboot.fstab_suffix=qcom androidboot.hardware=qcom cma=384M firmware_class.path=/vendor/firmware_mnt/image vangogh.dump=15000,60000 vangogh.runs=1440 vangogh.safereset=1 vangogh.nobarkpanic=1 printk.devkmsg=on kpti=off cgroup.memory=nokmem,nosocket msm.a620_ifpc=0 msm.enable_preemption=0 androidboot.init_fatal_reboot_target=recovery androidboot.init_log_severity=debug

# Inherit from the proprietary version
include vendor/xiaomi/vangogh/BoardConfigVendor.mk
