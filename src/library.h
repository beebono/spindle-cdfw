/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIBRARY_H
#define LIBRARY_H
#include <stdint.h>

/*
 * The games found on the storage. Under each root:
 *
 *   Game.chd                      also .cue .ccd .mds .iso .pbp
 *   Game/Game.cue, Game/...bin     a folder does not matter: the image counts
 *   Game (Disc 1).chd, (Disc 2)   one game
 *   Game.m3u                      one game, of the images it lists
 *   boxart/Game.jpg               its cover; .png and .jpeg too
 *   media/Game.png                its disc's label
 *
 * A picture for one disc of a set is named after that disc's image.
 */
#define MAX_DISCS 8
#define PATH_LEN 400
struct disc {
	char path[PATH_LEN];
	char title[128];	/* without "(USA)" and the like */
	int number;		/* in its set, from 1 */
	char cover[PATH_LEN], label[PATH_LEN];	/* pictures, or "" */
	int64_t drawn;		/* when those were made */
};
struct game {
	char name[160];		/* its saves are called this */
	int discs;
	struct disc disc[MAX_DISCS];
};
struct library {
	struct game *game;
	int n;
	uint64_t stamp;
};

void library_scan(struct library *l, const char *const *roots, int n);
void library_free(struct library *l);
/* Changes when files come, go or are renamed. */
uint64_t library_stamp(const char *const *roots, int n);
#endif
