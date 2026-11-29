#!/usr/bin/env -S PYTHONPATH=../../../tools/extract-utils python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

import os
import sys

_TOOLS_EXTRACT_UTILS = os.path.normpath(
    os.path.join(os.path.dirname(os.path.realpath(__file__)), '../../../tools/extract-utils')
)
if _TOOLS_EXTRACT_UTILS not in sys.path:
    sys.path.insert(0, _TOOLS_EXTRACT_UTILS)

from extract_utils.file import File
from extract_utils.fixups_blob import (
    BlobFixupCtx,
    blob_fixup,
    blob_fixups_user_type,
)
from extract_utils.main import (
    ExtractUtils,
    ExtractUtilsModule,
)

namespace_imports = [
    'device/xiaomi/sm7250-common',
    'hardware/xiaomi',
    'vendor/xiaomi/sm7250-common',
]


def blob_fixup_disable_camera_provider_rc(
    ctx: BlobFixupCtx,
    file: File,
    file_path: str,
    *args,
    **kwargs,
):
    """Disable legacy QTI camera provider; mainline 7.3 uses libcamera HAL."""
    with open(file_path, 'r', encoding='utf-8') as f:
        lines = f.read().splitlines()

    if any(line.strip() == 'disabled' for line in lines):
        return

    out = []
    inserted = False
    for line in lines:
        out.append(line)
        if not inserted and line.strip() == 'class hal':
            out.append('    # Mainline 7.3 uses libcamera HAL instead of QTI camera provider.')
            out.append('    disabled')
            inserted = True

    with open(file_path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')


def blob_fixup_sensors_hals_conf(
    ctx: BlobFixupCtx,
    file: File,
    file_path: str,
    *args,
    **kwargs,
):
    """Ensure touchprox (first) and udfps (last) sub-HALs are listed."""
    with open(file_path, 'r', encoding='utf-8') as f:
        lines = [line.strip() for line in f.read().splitlines() if line.strip()]

    if 'sensors.touchprox.so' not in lines:
        lines.insert(0, 'sensors.touchprox.so')
    if 'sensors.udfps.so' not in lines:
        lines.append('sensors.udfps.so')

    with open(file_path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines) + '\n')


blob_fixups: blob_fixups_user_type = {
    'vendor/etc/init/android.hardware.camera.provider@2.4-service_64.rc': blob_fixup()
        .call(blob_fixup_disable_camera_provider_rc),
    'vendor/etc/sensors/hals.conf': blob_fixup()
        .call(blob_fixup_sensors_hals_conf),
    'vendor/lib/hw/audio.primary.lito.so': blob_fixup()
        # NOP out Xiaomi xlog calls (ARM32)
        # 07 ad 01 eb (bl __android_log_print) + 52 b0 01 eb (bl send_haptic_data_to_xlog) -> nop
        .binary_regex_replace(
            b'\x07\xad\x01\xeb\x52\xb0\x01\xeb',
            b'\x07\xad\x01\xeb\x00\xf0\x20\xe3',
        )
        # 53 b0 01 eb + 56 b0 01 eb (bl send_EarsCompensation*_to_xlog) -> nop; nop
        .binary_regex_replace(
            b'\x53\xb0\x01\xeb\x56\xb0\x01\xeb',
            b'\x00\xf0\x20\xe3\x00\xf0\x20\xe3',
        )
        # 04 10 a0 e1 (cpy r1, r4) + 57 b0 01 eb (bl send_music_playback_to_xlog) -> nop
        .binary_regex_replace(
            b'\x04\x10\xa0\xe1\x57\xb0\x01\xeb',
            b'\x04\x10\xa0\xe1\x00\xf0\x20\xe3',
        )
        # 18 10 90 e5 (ldr r1, [r0, #0x18]) + 58 b0 01 eb (bl send_misound_data_to_xlog) -> nop
        .binary_regex_replace(
            b'\x18\x10\x90\xe5\x58\xb0\x01\xeb',
            b'\x18\x10\x90\xe5\x00\xf0\x20\xe3',
        )
        # Android 16 libaudioroute.so ABI compat (hardware/lineage/compat)
        .replace_needed('libaudioroute.so', 'libaudioroute-v34.so'),
    (
        'vendor/lib64/hw/audio.primary.lito.so',
        'vendor/lib/libaudioroute_ext.so',
        'vendor/lib64/libaudioroute_ext.so',
    ): blob_fixup()
        .replace_needed('libaudioroute.so', 'libaudioroute-v34.so'),
    'vendor/lib64/vendor.qti.hardware.camera.postproc@1.0-service-impl.so': blob_fixup()
        .sig_replace('21 00 80 52 9A 0A 00 94', '21 00 80 52 1F 20 03 D5'),
    'vendor/lib64/camera/components/com.mi.node.watermark.so': blob_fixup()
        .add_needed('libpiex_shim.so'),
}  # fmt: skip

module = ExtractUtilsModule(
    'vangogh',
    'xiaomi',
    blob_fixups=blob_fixups,
    namespace_imports=namespace_imports,
    check_elf=False,
)

if __name__ == '__main__':
    utils = ExtractUtils.device_with_common(module, 'sm7250-common', module.vendor)
    utils.run()
