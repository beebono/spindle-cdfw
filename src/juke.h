/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef JUKE_H
#define JUKE_H
#include <stdint.h>

#include "music.h"

/* The player's strip along the bottom: which track, the time, and a bar to
 * drag. The disc above it is the scene's. */
#define JUKE_SCALE .82f		/* the disc's size, to leave it room */

/* A finger, from the middle of the screen as it is held; 1 while it is the bar's. */
int juke_touch(float u, float v, int down, const struct music_now *now);
void juke_let_go(void);		/* without going there */
void juke_draw(uint32_t *px, int stride, int quarter, const struct music_now *now);
#endif
