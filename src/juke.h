/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef JUKE_H
#define JUKE_H
#include <stdint.h>

#include "music.h"

/* The player's strip along the bottom: which track, the time, and a bar to
 * drag. The disc above it is the scene's. */
#define JUKE_SCALE .82f		/* the disc's size, to leave it room */

/* A finger, from the middle of the screen as it is held, DOWN and whether it just BEGAN
 * to be; 1 while it is the bar's. */
int juke_touch(float u, float v, int began, int down, const struct music_now *now);
void juke_let_go(void);		/* without going there */
int juke_busy(void);		/* the bar's handle is on its way */

/* Hold, for the pocket: the screen is dark and nothing works but the power button. That
 * asks for a slide, for which the bar's handle goes to its start; without one it goes
 * back after a while and the screen is dark again. */
enum juke_hold { JUKE_FREE, JUKE_DARK, JUKE_ASKS };
enum juke_hold juke_held(void);
void juke_hold(int on);
void juke_ask(int64_t t);	/* or no longer */
int juke_slide(float u, float v, int began, int down);	/* a finger while it asks; 1: let go of Hold */
void juke_hold_step(int64_t t);

/* SHUFFLE: 1 album, 2 all; REPEAT: 1 song, 2 all */
void juke_draw(uint32_t *px, int stride, int quarter, const struct music_now *now, int shuffle,
	       int repeat, int a);
#endif
