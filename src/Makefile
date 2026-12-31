# SPDX-License-Identifier: GPL-2.0-or-later
CFLAGS ?= -O2 -g
ALL_CFLAGS = -std=gnu11 -Wall -Wextra $(CFLAGS)
HEADERS = $(wildcard *.h)

all: fliplog spindle

fliplog: fliplog.c imu.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)
spindle: spindle.c library.c menu.c art.c scene.c draw.c lid.c imu.c rumble.c core.c audio.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -pthread -o $@ $(filter %.c,$^) -lasound -ldl -lm

# for the computer: recorded openings through the tracker and the animation
replay: replay.c art.c scene.c draw.c lid.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) -O3 $(LDFLAGS) -pthread -o $@ $(filter %.c,$^) -lm

library-test: library-test.c library.c $(HEADERS)
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) -o $@ $(filter %.c,$^)

clean:
	rm -f fliplog spindle replay library-test
.PHONY: all clean
