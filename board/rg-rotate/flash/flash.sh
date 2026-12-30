#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Install Spindle on an RG Rotate from Linux, in one spd_dump session.
#
#   flash.sh [--no-rootfs] STOCK.pac DIR
#
#   STOCK.pac    the console's stock firmware package. The download loaders
#                (FDL1, FDL2) come out of it; Spindle ships neither.
#   DIR          the build's images folder
#   --no-rootfs  leave userdata alone (a new kernel on an installed system)
#
# Written:
#   splloader    spindle-spl.img, the SPL that starts Linux itself
#   boot_a       spindle-boot.img
#   userdata     spindle-rootfs.img. ANDROID'S DATA IS ERASED.
#
# The SPL does not start u-boot, so there is no bootloader to unlock or patch,
# and stock Android no longer starts. Every other partition is left alone: the
# coprocessors' firmware is read from them. Going back is the stock .pac.
#
# Put the console in FDL mode first (off, hold the FDL key, plug in USB).
# SPD_DUMP=/path/to/spd_dump picks the program.
set -eu
die() { echo "flash: $*" >&2; exit 1; }
rootfs=1
[ "${1:-}" = --no-rootfs ] && { rootfs=0; shift; }
[ $# -eq 2 ] || { sed -n '3,23p' "$0" | sed 's/^# \{0,1\}//'; exit 1; }
[ -s "$1" ] || die "no stock package $1"
d=$(cd "$2" && pwd)	# spd_dump does not resolve paths against our cwd
spd=${SPD_DUMP:-spd_dump}
command -v "$spd" >/dev/null || die "no $spd; set SPD_DUMP to spd_dump's path"
for f in spindle-spl.img spindle-boot.img spindle-rootfs.img; do
	[ -s "$d/$f" ] || die "missing $d/$f"
done

t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
python3 "$(dirname "$0")/pac-carve.py" "$1" "$t"
. "$t/fdl.conf"
case "$PRODUCT" in ums512_1h10*) ;; *) die "$1 is for $PRODUCT, not the RG Rotate (ums512_1h10)" ;; esac

set -- write_part splloader "$d/spindle-spl.img" write_part boot_a "$d/spindle-boot.img"
[ $rootfs = 1 ] && set -- "$@" write_part userdata "$d/spindle-rootfs.img"
echo "flash: waiting for the console in FDL mode"
"$spd" --wait 300 keep_charge 1 \
	fdl "$t/fdl1.bin" "$FDL1_BASE" fdl "$t/fdl2.bin" "$FDL2_BASE" exec \
	"$@" poweroff
echo "flash: done"
