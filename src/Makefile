# SPDX-License-Identifier: GPL-2.0-or-later
CFLAGS ?= -O2 -g
ALL_CFLAGS = -std=gnu11 -Wall -Wextra $(CFLAGS)

all: fliplog spin

fliplog: fliplog.c imu.c imu.h
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)
spin: spin.c scene.c draw.c lid.c imu.c rumble.c rumble.h scene.h lid.h imu.h
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -pthread -o $@ $(filter %.c,$^) -lm

# for the computer: recorded openings through the tracker and the animation
replay: replay.c scene.c draw.c lid.c scene.h lid.h imu.h
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -o $@ $(filter %.c,$^) -lm

clean:
	rm -f fliplog spin replay
.PHONY: all clean
