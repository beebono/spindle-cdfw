// SPDX-License-Identifier: GPL-2.0-or-later
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "juke.h"
#include "scene.h"

#define TALL	78
#define EDGE_X	40
#define LEN	(SIZE - 2 * EDGE_X)

static int down_before, dragging;
static float to;		/* 0..1 of the track */

void juke_let_go(void)
{
	dragging = 0;
}

int juke_touch(float u, float v, int down, const struct music_now *now)
{
	const int began = down && !down_before;

	down_before = down;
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

static void box(uint32_t *p, int x, int y, int w, int h, uint32_t c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			p[j * SIZE + i] = c;
}

void juke_draw(uint32_t *px, int stride, int quarter, const struct music_now *now)
{
	static uint32_t strip[SIZE * TALL];
	const uint32_t paper = rgb(.93f, .89f, .80f), dull = rgb(.50f, .49f, .47f);
	const uint32_t bright = rgb(.95f, .66f, .18f), off = rgb(.20f, .22f, .27f);
	const float share = dragging ? to : now->len > 0 ? fminf(1, now->pos / now->len) : 0;
	const int at = lrintf(share * LEN), pos = share * now->len, len = now->len;
	char s[40];

	memset(strip, 0, sizeof(strip));
	if (now->loaded)
		snprintf(s, sizeof(s), "%d/%d", now->track + 1, now->tracks);
	else
		snprintf(s, sizeof(s), "%s", now->failed ? "NO MUSIC" : "READING");
	draw_text(strip, SIZE, EDGE_X, 6, 4, paper, s);
	if (now->loaded) {
		snprintf(s, sizeof(s), "%d:%02d/%d:%02d", pos / 60, pos % 60, len / 60, len % 60);
		draw_text(strip, SIZE, SIZE - EDGE_X - (int)strlen(s) * 16 + 4, 6, 4,
			  dragging ? bright : dull, s);
	}
	box(strip, EDGE_X, 44, LEN, 12, off);
	box(strip, EDGE_X, 44, at, 12, now->playing || dragging ? bright : dull);
	box(strip, EDGE_X + at - 6, dragging ? 32 : 38, 12, dragging ? 36 : 24, paper);
	draw_card(px, stride, quarter, strip, SIZE, TALL, 0, SIZE - TALL);
}
