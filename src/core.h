/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef CORE_H
#define CORE_H
#include <stdint.h>

#include "library.h"

/*
 * The emulator, a libretro core, on a thread of its own, which makes every
 * call into it. The rest says what it wants and looks at the newest picture;
 * nothing here waits.
 */
struct picture {
	int w, h, pitch, deep;		/* deep: XRGB8888, else RGB565 */
	float aspect;
	unsigned int serial;		/* goes up with every new one */
	uint8_t *px;
};

int core_start(const char *so, const char *saves);
void core_stop(void);			/* saves first */

/* This disc of this game in the drive: resumes it, swapping if it was left on
 * another, or starts it from this one. Its guest, if it has one, only goes into a game
 * that was started before. Keeps a copy of G. */
void core_want(const struct game *g, int disc);
int core_ready(void);			/* it is */
int core_failed(void);			/* it cannot be */
void core_run(int on);			/* off saves */
int core_idle(void);			/* it has stopped, and saved */
void core_restart(void);		/* from the disc in the drive */
void core_tick(int n);			/* the screen refreshed, N times */
void core_pad(unsigned int buttons);	/* RETRO_DEVICE_ID_JOYPAD bits */
const struct picture *core_picture(void);	/* stays as it is until the next call */
float core_rumble(void);

/* The disc last used, and when; -1 without a save. After its own for a guest, whose path
 * goes to GUEST, PATH_LEN long. */
int core_last_disc(const struct game *g, int64_t *when, char *guest);

struct core_stats { int frames, slow, gaps, late; float ms, worst; };
void core_stats(struct core_stats *s);	/* since the last call */
#endif
