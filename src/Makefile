# SPDX-License-Identifier: GPL-2.0-or-later
CFLAGS ?= -O2 -g
ALL_CFLAGS = -std=gnu11 -Wall -Wextra $(CFLAGS)
HEADERS = $(wildcard *.h)

all: fliplog spindle

fliplog: fliplog.c imu.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)
CHDR ?= ../build/src/arqPSX/arqulators/deps/libchdr
spindle: spindle.c battery.c library.c tag.c song.c menu.c juke.c music.c art.c scene.c draw.c lid.c imu.c rumble.c core.c audio.c chdr.o mp3.o $(HEADERS)
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -pthread -I$(CHDR)/include -I$(CHDR)/../audio -o $@ $(filter %.c %.o,$^) -lasound -ldl -lm

# read .chd and .mp3: the copies in arqPSX's sources
chdr.o: $(CHDR)/unity.c
	$(CC) $(CFLAGS) -w -I$(CHDR)/include -c -o $@ $<

mp3.o: $(CHDR)/../audio/dr_mp3.h
	$(CC) $(CFLAGS) -w -DDR_MP3_IMPLEMENTATION -DDR_MP3_NO_STDIO -x c -c -o $@ $<

# for the computer: recorded openings through the tracker and the animation
replay: replay.c tag.c art.c scene.c draw.c lid.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -pthread -o $@ $(filter %.c,$^) -lm

library-test: library-test.c library.c tag.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)

clean:
	rm -f *.o fliplog spindle replay library-test
.PHONY: all clean
