/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>

/* Sound out, from one thread. The buffer is kept at a steady level by playing
 * very slightly faster or slower, so the game can run in step with the screen. */
void audio_open(void);				/* ahead of time: it takes a while */
void audio_rate(double in_hz);			/* what audio_write() is given */
void audio_write(const int16_t *lr, int frames);
int audio_hungry(void);				/* under its level: more is due */
void audio_pause(void);				/* ends softly, after what is queued */
void audio_level(float level);			/* 0..1, from any thread */
int audio_gaps(void);				/* times it ran dry; resets */
#endif
