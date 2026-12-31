/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>

/* Sound out: the game's, from the emulator's thread, and music, mixed. The buffer is kept at a steady level by playing
 * very slightly faster or slower, so the game can run in step with the screen. */
void audio_open(void);				/* ahead of time: it takes a while */
void audio_rate(double in_hz);			/* what audio_write() is given */
void audio_write(const int16_t *lr, int frames);
void audio_rest(int on);			/* gives the sound card up, for the system's sleep */
int audio_hungry(void);				/* under its level: more is due */
void audio_pause(void);				/* ends softly, after what is queued */
/* Headphones, a USB sound card, take the speaker's place while they are plugged in.
 * Levels are for one or the other, PHONES, and ignored if that is not what plays: what
 * is right for the speaker can hurt in the ears. Silent after a change until given. */
int audio_phones(void);				/* they are what plays */
int audio_unplugged(void);			/* they were pulled out: 1, once; the music has stopped */
void audio_level(float level, int phones);	/* 0..1, from any thread */
void audio_music(int on, int fade_ms);		/* takes it from music_read() */
void audio_music_level(float level, int phones);
/* Music only, and nobody to notice: works in bursts a sixth of a second apart, so that
 * the processor sleeps in between. */
void audio_drowsy(int on);
int audio_feed(void);				/* while there is no game: 0 if there is nothing to do, or
				 * else in how many ms it is to be called again */
int audio_gaps(void);				/* times it ran dry in the game; resets */
int audio_music_gaps(void);			/* or in the music alone */
#endif
