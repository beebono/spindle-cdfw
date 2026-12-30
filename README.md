# Spindle-CDFW

Custom firmware for the Anbernic RG Rotate (Unisoc T618) that makes it one
purpose-built object: a pocket PS1 whose swivel is the disc lid.

**State:** a minimal bring-up image. It builds; it has not been run on a device
yet. There is no frontend.

## Build

    make

Buildroot, the downloads and the output go in `build/` (about 15 GB; `BUILD=`
moves it). In `build/output/images`:

| File | Partition | What |
|---|---|---|
| `spindle-spl.img` | `splloader` | the SPL and its unsigned header ([ums512_spl](https://github.com/beebono/ums512_spl), `cfw`) |
| `spindle-boot.img` | `boot_a` | kernel, device tree, EL3 monitor |
| `spindle-rootfs.img` | `userdata` | the system, ext4, grown to the partition on first boot |

## Install

This replaces Android: its data is erased and it no longer starts. Going back
means flashing the stock `.pac`.

It needs [spd_dump](https://github.com/TomKing062/spreadtrum_flash) and the
console's stock `.pac`, which the download loaders are taken from. With the
console off, hold the FDL key and plug in USB, then:

    make flash PAC=/path/to/stock.pac

Only a console whose secure boot fuses are not blown accepts the unsigned SPL.

## How it starts

1. The boot ROM loads the SPL, which sets up DRAM and reads `boot_a`.
2. The SPL starts the EL3 monitor (PSCI: all cores, idle, suspend) and then
   Linux. There is no u-boot and no secure world.
3. The kernel's built-in first stage (`board/rg-rotate/initramfs`) mounts
   `userdata` and starts its init.
4. `S12firmware` copies the audio DSP's and the CM4's firmware from the stock
   partitions `l_agdsp` and `pm_sys`, then loads their drivers. The motion
   sensors are behind the CM4. No vendor firmware is shipped here.

A root shell and the kernel's log are on the USB port as a serial device
(`/dev/ttyACM0` on the host).

## Not working yet

- Wi-Fi and Bluetooth: the module is off, as nothing powers it without u-boot.
- The GPU's userspace is not in the image.

## Layout

- `board/rg-rotate/`: device tree, kernel configuration and patches, first
  stage, root file system overlay, installer.
- `package/`: the SPL and ALSA's use-case profiles.

The kernel patches are the Unisoc drivers mainline Linux 7.3.9 lacks, from
[linux-mainline-sprd](https://github.com/beebono/linux-mainline-sprd) and, for
the T820 parts they share files with, the
[Open Handheld Collective](https://github.com/OpenHandheldCollective/linux)
port.

## Licence

GPL-2.0-or-later (`COPYING`), except the device trees (GPL-2.0 OR MIT) and the
kernel patches (GPL-2.0, as the kernel). Each package keeps its own licence.
