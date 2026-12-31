/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ART_H
#define ART_H
#include <stdint.h>

/*
 * Covers and discs, made ready on a thread of their own: from the pictures
 * in boxart and media, or a placeholder where there is none.
 *
 * The disc's table is by angle and distance from the middle, as running sums
 * along the angle (see draw.c). It is kept small: reading it is what a frame's
 * time goes on.
 */
#define TURN	2048		/* columns: steps in a circle, a pixel at the rim */
#define WIDEST	256		/* the longest blur, 45 deg */
#define COLS	(TURN + WIDEST + 2)
#define RINGS	347		/* rows: pixels from the middle; the last is outside */
#define EDGE	344.f		/* the disc's radius, pixels: 60 mm */
#define MM	(EDGE / 60)

#define SMALL	360		/* half the screen */

struct art {
	const char *title;
	int palette, number, of;	/* the placeholder's; the NUMBERth disc of OF */
	int says;			/* what disc it says it is, in a set */
	enum { PLAIN, MULTI, SWAP } as;	/* a game that takes others' discs; one of those */
	const char *cover, *label;	/* pictures, or "" */
};
struct slot {
	int id;
	uint32_t *cover;	/* turned as the screen needs it */
	const uint32_t *small;	/* in its place, SMALL a side, till that is ready; or NULL */
	uint64_t *disc;		/* running sums, 21 bits a channel */
	int has_cover, has_disc;
	int pictured;		/* its cover is the picture, not a placeholder */
};

extern uint8_t gloss[RINGS];		/* how much light each ring takes */
extern uint8_t round_edge[RINGS];	/* rings to blend with the next one out */

void art_start(void);
/* What the ids stand for from here on, 0 to n - 1. The strings stay the caller's, until
 * the next call returns. */
void art_set(const struct art *arts, int n);
/* The ids to have ready, the most urgent first. None of them goes away. */
void art_focus(const int *ids, int n);
/* Never NULL; until it is ready, a blank stand-in. */
const struct slot *art_get(int id);
unsigned int art_news(void);		/* changes when something got ready */
int art_quarter(void);			/* turns of the covers, from the settings */

uint32_t rgb(float r, float g, float b);
#endif
