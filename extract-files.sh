#!/bin/bash
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
# Compatibility wrapper for LineageOS 23.2+ Python extract-utils.

set -e

MY_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ANDROID_ROOT="$(cd "${MY_DIR}/../../.." && pwd)"

# LineageOS 23.2 extract-utils requires Python 3.10+; fall back to AOSP prebuilt python3 if needed.
if ! python3 -c 'import sys; sys.exit(0 if sys.version_info >= (3, 10) else 1)' 2>/dev/null; then
    PREBUILT_PY_DIR="${ANDROID_ROOT}/prebuilts/build-tools/path/linux-x86"
    if [ -x "${PREBUILT_PY_DIR}/python3" ]; then
        export PATH="${PREBUILT_PY_DIR}:${PATH}"
    fi
fi

cd "${MY_DIR}"
exec "${MY_DIR}/extract-files.py" "$@"
