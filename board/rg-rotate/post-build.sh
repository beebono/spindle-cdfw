#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -e
mkdir -p "$1/lib/firmware/sprd"
python3 "$(dirname "$0")/pm_bootcode.py" "$1/lib/firmware/sprd/pm_bootcode.bin"
