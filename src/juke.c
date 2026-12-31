// SPDX-License-Identifier: GPL-2.0-or-later
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "juke.h"
#include "scene.h"

#define TALL	78
#define EDGE_X	40
#define LEN	(SIZE - 2 * EDGE_X)

#define ASK_US	15000000
#define DIM_US	500000		/* the handle's way back, before the screen goes dark */

static int dragging;
static enum juke_hold hold;
static int64_t asked;		/* since when */
static int sliding, strayed;
static float slid;		/* 0..1 */
static float shown;		/* where the handle is drawn, 0..1 */
static int glide;		/* frames for which it moves there softly */
static float to;		/* 0..1 of the track */

void juke_let_go(void)
{
	dragging = 0;
}

int juke_touch(float u, float v, int began, int down, const struct music_now *now)
{
	if (began)
		dragging = now->loaded && v > SIZE / 2 - TALL - 20;
	if (!dragging)
		return 0;
	if (down) {
		to = fmaxf(0, fminf(1, (u + LEN / 2.f) / LEN));
	} else {
		dragging = 0;
		music_seek(to * now->len);
	}
	return 1;
}

int juke_busy(void)
{
	return glide > 0;
}

enum juke_hold juke_held(void)
{
	return hold;
}

void juke_hold(int on)
{
	hold = on ? JUKE_DARK : JUKE_FREE;
	dragging = sliding = 0;
	slid = 0;
	glide = 30;
}

void juke_ask(int64_t t)
{
	if (hold == JUKE_ASKS) {
		juke_hold(1);
	} else {
		hold = JUKE_ASKS;
		asked = t;
		sliding = 0;
		slid = 0;
		glide = 30;
	}
}

/* From the handle all the way along, in one go. */
int juke_slide(float u, float v, int began, int down)
{
	const float at = (u + LEN / 2.f) / LEN, near = SIZE / 2 - TALL - 20;

	if (began) {
		strayed = 0;
		sliding = v > near && at < .12f;
	}
	if (!down || v < near - 100)
		strayed |= sliding;
	if (sliding && (!down || strayed)) {
		sliding = 0;
		glide = 30;
	}
	slid = sliding ? fmaxf(0, fminf(1, at)) : 0;
	if (slid < .93f)
		return 0;
	juke_hold(0);
	return 1;
}

void juke_hold_step(int64_t t)
{
	if (hold != JUKE_ASKS || (sliding && t - asked < 2 * ASK_US))
		return;
	if (t - asked > ASK_US && slid >= 0) {
		sliding = 0;
		slid = -1;		/* back to where the music is */
		glide = 30;
		asked = t - ASK_US - 1;
	}
	if (t - asked > ASK_US + DIM_US)
		juke_hold(1);
}

static void box(uint32_t *p, int x, int y, int w, int h, uint32_t c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			p[j * SIZE + i] = c;
}

#define ICON 11
static const char *const icons[4][ICON] = {
	{	/* a CD: shuffle the album */
		"...#####...", ".#########.", ".#######o#.", "#######o###", "####...####", "####...####",
		"####...####", "###o#######", ".#o#######.", ".#########.", "...#####...",
	}, {	/* an A in place of its hole: everything */
		"...#####...", ".#########.", ".#########.", "#####.#####", "####.#.####", "####...####",
		"####.#.####", "####.#.####", ".#########.", ".#########.", "...#####...",
	}, {	/* a loop: the song */
		".......#...", ".########..", "#......#..#", "#.........#", "#.........#", "#.........#",
		"#.........#", "#.........#", "#.........#", "#.........#", ".#########.",
	}, {	/* with an A in it: everything */
		".......#...", ".########..", "#......#..#", "#....#....#", "#...#.#...#", "#...###...#",
		"#...#.#...#", "#...#.#...#", "#.........#", "#.........#", ".#########.",
	},
};

static void icon(uint32_t *p, int x, int y, int size, const char *const *rows, uint32_t c, uint32_t shine)
{
	for (int j = 0; j < ICON; j++)
		for (int i = 0; i < ICON; i++)
			if (rows[j][i] != '.')
				box(p, x + i * size, y + j * size, size, size, rows[j][i] == 'o' ? shine : c);
}

void juke_draw(uint32_t *px, int stride, int quarter, const struct music_now *now, int shuffle,
	       int repeat, int a)
{
	static uint32_t strip[SIZE * TALL];
	const uint32_t paper = rgb(.93f, .89f, .80f), dull = rgb(.50f, .49f, .47f);
	const uint32_t bright = rgb(.95f, .66f, .18f), off = rgb(.20f, .22f, .27f);
	const int asks = hold == JUKE_ASKS && slid >= 0;
	const float share = dragging ? to : now->len > 0 ? fminf(1, now->pos / now->len) : 0;
	const int pos = share * now->len, len = now->len;
	int at;
	char s[40];

	if (glide > 0)
		glide--;
	shown += ((asks ? slid : share) - shown) * (glide && !sliding ? .2f : 1);
	at = lrintf(shown * LEN);
	memset(strip, 0, sizeof(strip));
	if (asks)
		snprintf(s, sizeof(s), "SLIDE TO UNLOCK");
	else if (now->loaded)
		snprintf(s, sizeof(s), "%d/%d", now->track + 1, now->tracks);
	else
		snprintf(s, sizeof(s), "%s", now->failed ? "NO MUSIC" : "READING");
	draw_text(strip, SIZE, asks ? (SIZE - 15 * 16 + 4) / 2 : EDGE_X, 6, 4, paper, s);
	if (now->loaded && !asks) {
		snprintf(s, sizeof(s), "%d:%02d/%d:%02d", pos / 60, pos % 60, len / 60, len % 60);
		draw_text(strip, SIZE, SIZE - EDGE_X - (int)strlen(s) * 16 + 4, 6, 4,
			  dragging ? bright : dull, s);
	}
	if (now->loaded && !asks) {
		const int each = ICON * 3 + 18, n = !!shuffle + !!repeat;
		int x = (SIZE - n * each + 18) / 2;

		if (shuffle)
			icon(strip, x, 2, 3, icons[shuffle - 1], bright, paper);
		if (repeat)
			icon(strip, x + !!shuffle * each, 2, 3, icons[1 + repeat], bright, paper);
	}
	box(strip, EDGE_X, 44, LEN, 12, off);
	box(strip, EDGE_X, 44, at, 12, now->playing || dragging ? bright : dull);
	if (asks)
		box(strip, EDGE_X + at - 24, 32, 48, 36, sliding ? bright : paper);
	else
		box(strip, EDGE_X + at - 6, dragging ? 32 : 38, 12, dragging ? 36 : 24, paper);
	draw_card(px, stride, quarter, strip, SIZE, TALL, 0, SIZE - TALL, a);
}
