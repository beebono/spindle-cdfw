/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SONG_H
#define SONG_H
#include <stdint.h>

/* An .mp3 or .wav, read into memory whole, as 44.1 kHz stereo. One at a time. */
int song_open(const char *path);	/* 0, or -1 */
void song_close(void);
long song_frames(void);
void song_seek(long frame);
int song_read(int16_t *lr, int frames);	/* fewer only at the end */
/* Seconds, by a look at its start; 0 if it could not be on a CD as it is: 44.1 kHz, and of a
 * .wav also 16 bits and stereo. For any thread. */
float song_on_cd(const char *path);
#endif
