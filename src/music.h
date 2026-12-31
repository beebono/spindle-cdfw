/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MUSIC_H
#define MUSIC_H
#include <stdint.h>

#include "library.h"

/*
 * Plays the audio tracks of a disc image (.chd or .cue), or the songs in an
 * album's folder, on threads of its own; nothing here waits. Of a disc's tracks
 * those under 20 s are left out as jingles and effects, and so are silent ones,
 * which some discs have in place of music.
 */
struct music_now {
	char path[PATH_LEN];	/* the image, or "" */
	int loaded, failed;	/* neither: it is being looked at */
	int playing;
	int track, tracks;	/* from 0 */
	int listed;		/* the track among what music_tunes() counts */
	int over;		/* goes up when it has come to its end by itself */
	float pos, len;		/* seconds */
};

int music_tunes(const char *path);	/* how many, without a look at what they sound like */
/* Writes a cue sheet to TO that makes an audio CD of an album, in the order it is played in.
 * Returns its tracks: as many as there is room for, of the songs that can be on one. */
int music_cue(const char *path, const char *to);
void music_start(void);
/* Stops what plays. LISTED: the track to begin with, or -1 for what the order says. */
void music_load(const char *path, int fade_ms, int listed);
/* In a random order; the one track over and over; all of it over and over; or only the
 * one track, as someone else sees to the next. */
void music_order(int shuffle, int repeat_one, int repeat_all, int alone);
void music_play(int on, int fade_ms);
void music_skip(int way);		/* back goes to this one's start first */
void music_seek(float seconds);
void music_now(struct music_now *now);

/* audio.c's: the next frames at 44.1 kHz; how many there were, or -1 at the
 * end of the disc. */
int music_read(int16_t *lr, int frames);
#endif
