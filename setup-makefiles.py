#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

import os
import sys

if __name__ == '__main__':
    script_dir = os.path.dirname(os.path.realpath(__file__))
    os.chdir(script_dir)
    extract_script = os.path.join(script_dir, 'extract-files.py')
    os.execv(extract_script, [extract_script, '--regenerate_makefiles', *sys.argv[1:]])
