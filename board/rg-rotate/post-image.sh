#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# What flash.sh writes: spindle-spl.img (from the ums512-spl package),
# spindle-boot.img (kernel, device tree, EL3 monitor) and spindle-rootfs.img.
set -e
cd "$1"
python3 mk_cfw_boot.py Image rg-rotate.dtb spindle-boot.img monitor.bin
ln -sf rootfs.ext2 spindle-rootfs.img
[ "$(stat -c %s spindle-boot.img)" -le 67108864 ] || { echo "spindle-boot.img is over boot_a's 64 MiB" >&2; exit 1; }
