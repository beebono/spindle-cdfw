#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Checks which games the library finds in a folder of empty files.
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
make -s -C "$here/src" library-test CFLAGS="-O1 -g -fsanitize=address,undefined"
mv "$here/src/library-test" "$t/run"
g="$t/games"; mkdir -p "$g/boxart" "$g/media" "$g/saves"; cd "$g"

# plain, with pictures in either kind and case
touch Rayman.chd boxart/Rayman.JPG media/rayman.png
# a folder that is one game, and one with games in it
mkdir "Wip3out (Europe)"; touch "Wip3out (Europe)/Wip3out (Europe).cue" "Wip3out (Europe)/Wip3out (Europe) (Track 1).bin" boxart/Wip3out.png
mkdir Racing; touch Racing/A.chd Racing/B.cue Racing/B.bin
# sets by name: loose, in a folder, with a picture each, or one for all
touch "Epic (USA) (Disc 2).chd" "Epic (USA) (Disc 1).chd" "boxart/Epic (USA).png" "media/Epic (USA) (Disc 1).png" "media/Epic (USA) (Disc 2).png"
mkdir "Saga"; for i in 1 2 3; do touch "Saga/Saga - Disc $i.cue" "Saga/Saga - Disc $i.bin"; done
touch "Tale (Disc 1 of 2) (Rev 1).chd" "Tale (Disc 2 of 2) (Rev 1).chd"
# lists: of a set, and one that borrows another game's disc
mkdir lists; touch "lists/Long (Disc 1).chd" "lists/Long (Disc 2).chd"
printf '#EXTM3U\r\nlists/Long (Disc 1).chd\r\nlists/Long (Disc 2).chd\r\n' >"Long.m3u"
touch "Car.chd" "Car 2.chd" boxart/Car.png; printf 'Car 2.chd\nCar.chd\ngone.chd\n' >"Car 2.m3u"
# games that take other discs
touch Ribbon.chd Monster.chd Odd.chd; printf 'Ribbon.chd\r\n*JUKE\r\n' >Ribbon.m3u; printf 'Monster.chd\n*both \n' >Monster.m3u; printf 'Odd.chd\n*ALL\n' >Odd.m3u
# not games, or games twice
touch notes.txt .hidden.chd "._Rayman.chd" loose.bin saves/Rayman.srm Rayman.iso "Discworld.cue" "Discworld.iso"

cat >"$t/want" <<'W'
A
  1 Racing/A.chd [A] - -
B
  1 Racing/B.cue [B] - -
Car
  1 Car.chd [Car] boxart/Car.png -
Car 2
  1 Car 2.chd [Car 2] - -
  2 Car.chd [Car] boxart/Car.png -
Discworld
  1 Discworld.cue [Discworld] - -
Epic (USA)
  1 Epic (USA) (Disc 1).chd [Epic] boxart/Epic (USA).png media/Epic (USA) (Disc 1).png
  2 Epic (USA) (Disc 2).chd [Epic] boxart/Epic (USA).png media/Epic (USA) (Disc 2).png
Long
  1 lists/Long (Disc 1).chd [Long] - -
  2 lists/Long (Disc 2).chd [Long] - -
Monster *BOTH
  1 Monster.chd [Monster] - -
Odd
  1 Odd.chd [Odd] - -
Rayman
  1 Rayman.chd [Rayman] boxart/Rayman.JPG media/rayman.png
Ribbon *JUKE
  1 Ribbon.chd [Ribbon] - -
Saga
  1 Saga/Saga - Disc 1.cue [Saga] - -
  2 Saga/Saga - Disc 2.cue [Saga] - -
  3 Saga/Saga - Disc 3.cue [Saga] - -
Tale (Rev 1)
  1 Tale (Disc 1 of 2) (Rev 1).chd [Tale] - -
  2 Tale (Disc 2 of 2) (Rev 1).chd [Tale] - -
Wip3out (Europe)
  1 Wip3out (Europe)/Wip3out (Europe).cue [Wip3out] boxart/Wip3out.png -
W
"$t/run" "$g" >"$t/got" 2>"$t/said"
diff -u "$t/want" "$t/got" && echo "library: as it should be"
# albums, one with a folder of its own in it, loose songs, and one of nothing
m="$t/more"; mkdir -p "$m/music/Zed" "$m/music/Artist/First" "$m/music/None"; cd "$m"
touch B.chd music/Zed/2.mp3 music/Zed/1.WAV music/Zed/Cover.PNG music/Zed/folder.jpg music/Artist/First/a.mp3 music/None/notes.txt music/loose.mp3
"$t/run" "$m" albums >"$t/got"; "$t/run" "$m" | grep -q music && echo "albums among the games"
printf 'B\n  1 B.chd [B] - -\nFirst\n  1 music/Artist/First [First] - -\nUnsorted\n  1 music [Unsorted] - -\nZed\n  1 music/Zed [Zed] music/Zed/Cover.PNG music/Zed/Cover.PNG\n' >"$t/want"
diff -u "$t/want" "$t/got" && echo "albums: as they should be"
mkdir "$t/empty"; test -z "$("$t/run" "$t/empty")"
