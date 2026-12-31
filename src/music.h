/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MUSIC_H
#define MUSIC_H
#include <stdint.h>

#include "library.h"

/*
 * Plays the audio tracks of a disc image (.chd or .cue), on threads of its
 * own; nothing here waits. Tracks under 20 s are left out as jingles and
 * effects, and so are silent ones, which some discs have in place of music.
 */
struct music_now {
	char path[PATH_LEN];	/* the image, or "" */
	int loaded, failed;	/* neither: it is being looked at */
	int playing;
	int track, tracks;	/* from 0 */
	float pos, len;		/* seconds */
};

int music_tunes(const char *path);	/* how many such tracks, by its header alone */
void music_start(void);
void music_load(const char *path, int fade_ms);	/* stops what plays */
void music_play(int on, int fade_ms);
void music_skip(int way);		/* back goes to this one's start first */
void music_seek(float seconds);
void music_now(struct music_now *now);

/* audio.c's: the next frames at 44.1 kHz; how many there were, or -1 at the
 * end of the disc. */
int music_read(int16_t *lr, int frames);
#endif
