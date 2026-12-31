# Spindle-CDFW

Custom firmware for the Anbernic RG Rotate (Unisoc T618) that makes it one
purpose-built object: a pocket PS1 whose swivel is the disc lid.

With the lid closed it shows the covers of your games. Opening the lid spins the disc up
and starts the game; closing it pauses and saves, and opening it again goes on from there.
It plays music albums as well.

**State:** first beta, running on two consoles. Games, saves, disc
swaps, music, USB-C headphones, sleep and file transfer over USB work.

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

It needs [spd_dump](https://github.com/TomKing062/action_spd_dump_it) and the
console's stock `.pac`, which the download loaders are taken from. Run

    make flash PAC=/path/to/stock.pac

and, with the console off and its lid open, hold the Home/Back button (one button, in the
middle of the joypad) and plug in USB.

The way back to stock, in download mode again (it erases the internal storage too, and
the stock package alone would leave slot A active, which has no valid image):

    spd_dump pac /path/to/stock.pac erase_part userdata set_active b poweroff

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

## USB

Plugged into a computer, the console is two things at once:

- an MTP device with a **Games** folder (`/games` on the console) and, if a card
  was in at boot, the **SD card**. Linux and Windows have MTP built in; macOS
  needs an app for it. It is MTP and not a disk because the Games folder is on
  the running system's own file system;
- a serial port (`/dev/ttyACM0` on Linux) with a root shell and the kernel's log.

USB-C headphones, and adapters with their own DAC, take over from the speaker while they
are plugged in, at a volume of their own (`phones` in the settings). Pulling them out
pauses music; a game goes on over the speaker. Passive USB-C to 3.5 mm adapters have no
DAC and do not work.

## Games

Copy them into the Games folder over USB, or onto an SD card. The covers follow
within a few seconds.

| Put there | What it is |
|---|---|
| `Game.chd` (or `.cue`, `.ccd`, `.mds`, `.iso`, `.pbp`) | a game |
| `Game/Game.cue` with its `.bin` files | the same; folders only keep things tidy |
| `Game (Disc 1).chd`, `Game (Disc 2).chd` | one game of two discs |
| `Game.m3u` | one game, of the discs it lists |
| `Game.m3u` with a line `*GAME`, `*JUKE` or `*BOTH` | a game that takes other discs too, see below |
| `boxart/Game.jpg` or `.png` | its cover |
| `media/Game.jpg` or `.png` | its disc's label |

A picture has the name of the game, or of one disc's file for that disc alone.
"(USA)" and the like may differ. Without a picture there is a placeholder.

[Skraper](https://www.skraper.net) can get them from
[ScreenScraper](https://www.screenscraper.fr) with your login there: have it save
only the 2D box front, to `boxart`, and the support texture, to `media`, under the
games' file names.

`tools/getart.py FOLDER` does the same for developers who have ScreenScraper
developer credentials of their own. None come with it; keep yours out of forks.

No BIOS file is needed: arqPSX's own open one is used.

## Playing

- **Choose:** with the lid closed, swipe sideways for games, and up and down for the discs
  of one. A hard flick goes past several games; L1 and R1 go to the previous and next letter.
- **Play:** open the lid. The disc follows it, and the game starts or goes on.
- **Stop:** close the lid. The game pauses and is saved.
- **Swap discs:** close the lid, swipe up or down to the other disc, and open it again.

Some games read any disc that is put in, such as Vib-Ribbon with a music CD, or Monster
Rancher. Give such a game an `.m3u` with its own disc, and a line for what it takes:

```
Vib-Ribbon (Europe).chd
*JUKE
```

`*GAME` is the discs of all games; `*JUKE` is all that has music, your albums and the games
with audio tracks; `*BOTH` is everything. Its cover says MULTIDISC. Once it has been started,
all those discs, marked SWAP, are above and below its own, the last one used next to it; L1
and R1 go by letter among them. Choose one when the game asks for it, and its own disc when it
wants that back.

An album goes in as an audio CD, so it ends at 79 minutes. Songs that do not fit are left out,
and so are those that are not 44.1 kHz.

The side button shows a menu, with the lid open or closed: volume, brightness, how strongly
the game and the disc shake the console, and, in a game, a restart (hold right or Cross).
MODE and CROSSFADE are about music, see below; MODE is there with the lid closed only. The
side button or Circle closes the menu. With the lid closed, drag the bars, or choose a row
with L1 and R1 and change it with L2 and R2.

At the top of the menu is the battery, in four slices; at 10% and under it is empty and red.
A bolt beside it, and in the corner of the covers and of the player, means that the cable is powering the
console, still charging or full.

With music on show, the screen dims to 30% after half a minute without a touch or a button,
and any of them brings it back: `dim` and `dim_s` in the settings' file. `dim 100` is never.

Saves go to `/games/saves`. Every setting is in `/games/spindle.conf`; `developer 1` there
puts them all in the menu.

## Sleep and power

A short press of the power button puts the console to sleep, in a game too, which is
saved first. The button or opening the lid wakes it, in about a second; closing the lid
does not. While music plays with the lid closed it locks instead: see below.

Held for two seconds, the button turns the console off. It goes dark and buzzes when it
can be let go; a game is saved first. With a USB cable in, it starts again by itself.

## Music

Albums go in a `music` folder beside the games, a folder each, as `.mp3` or `.wav`. They
are played by the track numbers in their tags. The picture is a `cover.jpg` or `.png` in
the folder, or else the one in the songs. Songs in `music` itself make the album "Unsorted".

MODE in the menu, with the lid closed, chooses what is listed: GAME, the games; JUKE, all
that has music; BOTH, the games and the albums. In JUKE a game's disc is there for its
audio tracks, if it has two or more. Those under 20 s and silent ones are left out. Most
games keep their music in their own data instead, which this does not play.

Opening the lid plays an album or a disc, and it goes on with the lid closed.

| | Lid open | Lid closed |
|---|---|---|
| Previous, next | left, right, L1, R1 | L1, R1 |
| 10 s back, on | L2, R2 | L2, R2 |
| Play, pause | Cross, Start, L1+R1 | L1+R1 |
| Go to a place | drag the bar | drag the bar |
| Shuffle: off, the album (a CD), everything (an A) | Square | |
| Repeat: off, the song (a loop), everything played (an A in it) | Triangle | |
| Look for another disc | | swipe the disc away |

For the pocket, press the power button with the lid closed: the display goes off, the
music plays on and every other button is ignored. Press it again and slide the handle all
the way along to unlock, or open the lid. The volume keys work while it asks for that.

A game that is opened fades the music out; CROSSFADE in the menu makes it stop at once.

## Left out on purpose

- **Wi-Fi and Bluetooth.** The drivers are not built and the module is never powered.
  Games and music go over by USB or SD card, and headphones plug into USB-C.
- **The GPU.** The CPU draws everything. In the game it was measured with, drawing with
  Panfrost took more power, not less (194 mA against 181).
- **Changing SD cards while it runs.** A card is looked for at boot; after putting one in,
  turn the console off and on.
- **The kernel's motion sensor driver.** It gets no data from the CM4 here, so `src/imu.c`
  asks for the sensor's registers through the CM4 itself. Following the lid needs no more.

## Layout

- `board/rg-rotate/`: device tree, kernel configuration and patches, first
  stage, root file system overlay, installer.
- `src/`: the console's own programs. `spindle` is all that it shows, from boot on. Its
  log is `/var/log/spindle.log`, gone at a restart.
  `fliplog` logs the lid's motion to `/games/flips`. `make -C src replay` builds
  a tool for the computer that puts such logs through the same lid tracker and
  animation, and `tools/library-test.sh` checks which games are found in a folder.
- `package/`: those programs, [arqPSX](https://github.com/Arqulation/arqPSX), the SPL and ALSA's use-case profiles.
- `tools/flipreport.py`: reports what `fliplog`'s logs say, on the computer.
- `tools/getart.py`: gets box art and disc labels, with your own developer credentials.

The kernel patches are the Unisoc drivers mainline Linux 7.3.9 lacks, from
[linux-mainline-sprd](https://github.com/beebono/linux-mainline-sprd) and, for
the T820 parts they share files with, the
[Open Handheld Collective](https://github.com/OpenHandheldCollective/linux)
port.

## Licence

GPL-2.0-or-later (`COPYING`), except the device trees (GPL-2.0 OR MIT) and the
kernel patches (GPL-2.0, as the kernel). Each package keeps its own licence.
