#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Write the T618 CM4's boot stub, which the sprd_pmsys driver puts in the
CM4's IRAM (0x800000) before it starts the core:  pm_bootcode.py OUT

The words are the array Unisoc's sharkl5pro u-boot (GPL-2.0+) copies there,
read from the RG Rotate's stock u-boot 1.42. The stub is a vector table and
one routine: it maps the CM4's instruction and data caches over its address
space, turns them on, and jumps to pm_sys in DRAM.

(Not to be confused with u-boot's g_loader, which is ARM code for the modem's
Cortex-R5.)
"""
import struct
import sys

WORDS = (
    0x00003800, 0x00000009,              # initial stack; reset vector, 0x8
    # 0x08: r0 = first cache controller; region bounds in r3-r9, r12
    0xf44f4818, 0xf44f2380, 0xf04f06c0, 0x1d026800, 0x1440f44f, 0x05a0f44f,
    0x07e0f44f, 0x0900f44f, 0x0c10f44f,
    0x8024f8c0, 0x12f8e882,              # 0x2c: write the bounds
    0xf8df6c02, 0xea42a038, 0x6402020a,  # 0x34: enable the regions
    0x527cea4f, 0x490b6582,              # 0x40; r1 = second controller
    0x0e04f101, 0x8024f8c1, 0x12f8e88e,  # 0x48: the same for it
    0xea436c0b, 0x640b030a, 0xf240658a,
    0x60022202, 0x4804600a,              # 0x60: both on
    0x00004687,                          # 0x68: mov pc, r0
    0x60600000, 0x20000002, 0x60400000,  # literals: controller, enables, controller
    0x10040000,                          # pm_sys (0x88040000) as the CM4 fetches it
)

with open(sys.argv[1], "wb") as f:
    f.write(struct.pack("<%dI" % len(WORDS), *WORDS))
