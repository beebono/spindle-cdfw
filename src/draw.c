// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Drawing by the CPU. Every pixel's distance and angle from the middle are
 * worked out once. The disc is stored by those two, as running sums along the
 * angle, so turning it is an offset and blurring it along its motion is one
 * subtraction, however far it turns in a frame. art.c makes it.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "art.h"
#include "core.h"
#include "scene.h"

static uint8_t sheen[TURN];
static uint32_t *where;		/* radius in 1/16 px << 16 | angle in 1/65536 turn */

static void make_where(int y0, int y1)
{
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < SIZE; x++) {
			float dx = x - (SIZE - 1) / 2.f, dy = y - (SIZE - 1) / 2.f;
			float a = atan2f(dy, dx) / (2 * (float)M_PI);

			where[y * SIZE + x] = (uint32_t)(hypotf(dx, dy) * 16 + .5f) << 16 |
					      ((int)lrintf(a * 65536) & 0xffff);
		}
}

void draw_init(void (*run)(void (*job)(int y0, int y1)))
{
	where = malloc(SIZE * SIZE * 4);
	if (!where)
		abort();
	for (int i = 0; i < TURN; i++) {
		/* two opposite wedges of light, as on any disc */
		float c = cosf(i * 2 * (float)M_PI / TURN);

		sheen[i] = lrintf(255 * powf(c * c, 24));
	}
	run(make_where);
}

/* a to b by k of 256 */
static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t k)
{
	uint32_t rb = a & 0xff00ff, g = a & 0x00ff00;

	rb += (((b & 0xff00ff) - rb) * k) >> 8;
	g += (((b & 0x00ff00) - g) * k) >> 8;
	return (rb & 0xff00ff) | (g & 0x00ff00);
}

/* --- the game's picture, scaled to 4:3 across the screen --- */

static const struct picture *shown;
static struct { uint16_t at, by; } across[SIZE];	/* pixel, and 256ths of the next */
static int left, wide, top, tall;

void draw_game(const struct picture *p)
{
	static int w;
	static float aspect;

	shown = p;
	if (!p || !p->w || (p->w == w && p->aspect == aspect))
		return;
	w = p->w;
	aspect = p->aspect;
	wide = aspect >= 1 ? SIZE : lrintf(SIZE * aspect);
	tall = aspect >= 1 ? lrintf(SIZE / aspect) : SIZE;
	left = (SIZE - wide) / 2;
	top = (SIZE - tall) / 2;
	for (int x = 0; x < wide; x++) {
		float at = fmaxf(0, fminf(w - 1.001f, (x + .5f) * w / wide - .5f));

		across[x].at = at;
		across[x].by = (at - (int)at) * 256;
	}
}

/* One line of the core's picture as XRGB8888. */
static void source_line(int y, uint32_t *out)
{
	const uint8_t *row = shown->px + (size_t)y * shown->pitch;

	if (shown->deep) {
		memcpy(out, row, shown->w * 4);
		return;
	}
	for (int x = 0; x < shown->w; x++) {
		uint32_t p = ((const uint16_t *)row)[x];
		uint32_t r = p >> 11, g = p >> 5 & 63, b = p & 31;

		out[x] = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
	}
}

static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t k);

/* Screen row y of the game. "lines" keeps two source lines, already as wide as
 * the screen shows them: there are fewer of those than rows, and what is left to
 * do for each row is the same for all of its pixels, so done many at a time. */
struct lines { int y[2]; uint32_t px[2][SIZE]; };
static void game_row(int y, uint32_t *restrict out, struct lines *l)
{
	const uint32_t *a, *b;
	float at;
	int y0, by;

	if (!shown || !shown->w || y < top || y >= top + tall) {
		memset(out, 0, SIZE * 4);
		return;
	}
	at = fmaxf(0, fminf(shown->h - 1.001f, (y - top + .5f) * shown->h / tall - .5f));
	y0 = at;
	by = (at - y0) * 256;
	for (int i = 0; i < 2; i++)
		if (l->y[(y0 + i) & 1] != y0 + i) {
			uint32_t *to = l->px[(y0 + i) & 1], line[1024];

			source_line(y0 + i, line);
			for (int x = 0; x < wide; x++)
				to[x] = blend(line[across[x].at], line[across[x].at + 1], across[x].by);
			l->y[(y0 + i) & 1] = y0 + i;
		}
	a = l->px[y0 & 1];
	b = l->px[(y0 + 1) & 1];
	memset(out, 0, left * 4);
	for (int x = 0; x < wide; x++)
		out[left + x] = blend(a[x], b[x], by);
	memset(out + left + wide, 0, (SIZE - left - wide) * 4);
}

/* --- the picker --- */

void draw_to_cover(float x, float y, float *u, float *v)
{
	const float us[] = { x, y, -x, -y }, vs[] = { y, -x, -y, x };

	*u = us[art_quarter()];
	*v = vs[art_quarter()];
}

void draw_slide(const struct slide *s, uint32_t *px, int stride, int y0, int y1)
{
	const float xs[] = { s->u, -s->v, -s->u, s->v }, ys[] = { s->v, s->u, -s->v, -s->u };
	const int dx = lrintf(xs[art_quarter()]), dy = lrintf(ys[art_quarter()]);
	/* the other one comes in from where this one leaves */
	const int bx = dx ? dx - (dx > 0 ? 1 : -1) * (SIZE + GAP) : 0;
	const int by = dy ? dy - (dy > 0 ? 1 : -1) * (SIZE + GAP) : 0;
	const uint32_t back = rgb(.02f, .022f, .03f);

	for (int y = y0; y < y1; y++) {
		uint32_t *out = px + (size_t)y * stride;

		for (int x = 0; x < SIZE; x++)
			out[x] = back;
		for (int i = 0; i < 2; i++) {
			const struct slot *art = i ? s->b : s->a;
			int ox = i ? bx : dx, sy = y - (i ? by : dy);
			int from = ox > 0 ? ox : 0, to = ox < 0 ? SIZE + ox : SIZE;

			if (!art || sy < 0 || sy >= SIZE || to <= from)
				continue;
			if (art->small)
				for (int x = from; x < to; x++)
					out[x] = art->small[sy / 2 * SMALL + (x - ox) / 2];
			else
				memcpy(out + from, art->cover + sy * SIZE + from - ox, (to - from) * 4);
		}
	}
}

void draw_rows(const struct frame *f, uint32_t *px, int stride, int y0, int y1)
{
	/* the blur's length, never under a pixel at the rim */
	const int w = fmaxf(2, fminf(WIDEST, fabsf(f->turned) * conf.blur * TURN / 360));
	const uint32_t inv = (1u << 24) / (w * 16);
	const float mid = f->turn - f->turned * conf.blur / 2;
	const uint32_t off = (uint32_t)(int64_t)llrintf(-mid * 65536 / 360) -
			     (uint32_t)w * (65536 / TURN) / 2;
	const uint32_t lamp = (uint32_t)(int64_t)llrintf((-60 - f->light) * 65536 / 360);
	const uint32_t zoom = lrintf(65536 / f->scale / 16);	/* 1/16 px to px */
	const uint32_t shine = lrintf(conf.shine * 256);
	const uint32_t ga = lrintf(fmaxf(0, fminf(1, f->game)) * 256);
	const int ca = lrintf(fmaxf(0, fminf(1, f->cover_a)) * 256);
	const int rim = lrintf(fminf(4000, f->cover) * 16);
	const int slope = lrintf(65536 / (fmaxf(1, conf.soft) * 16));
	const uint64_t *disc = f->art->disc;
	const uint32_t *cover = f->art->cover, *small = f->art->small;
	struct lines lines = { .y = { -1, -1 } };
	uint32_t game[SIZE];

	for (int y = y0; y < y1; y++) {
		const uint32_t *wh = where + y * SIZE;
		uint32_t *out = px + (size_t)y * stride;

		if (ga)
			game_row(y, game, &lines);
		if (ga >= 256 && !ca) {
			memcpy(out, game, sizeof(game));
			continue;
		}
		for (int x = 0; x < SIZE; x++) {
			uint32_t r = wh[x] >> 16, th = wh[x] & 0xffff, c = 0;
			int k = ca ? ((rim - (int)r) * slope) >> 8 : 0;

			k = k < 0 ? 0 : k > 256 ? 256 : k;
			k = k * ca >> 8;
			if (k < 256 && ga < 256) {
				/* the angle in columns and sixteenths of one */
				uint32_t rz = r * zoom, i = (rz + 32768) >> 16, a = (th + off) & 0xffff;
				uint32_t part = a >> 1 & 15;
				const uint64_t *row;
				uint64_t s;
				uint32_t R, G, B, l;

				if (rz >> 16 < RINGS && round_edge[rz >> 16])
					i = rz >> 16;
				i = i < RINGS ? i : RINGS - 1;
				row = disc + (size_t)i * COLS + (a >> 5);
				s = (row[w] - row[0]) * (16 - part) + (row[w + 1] - row[1]) * part;
				if (round_edge[i]) {
					/* s has 21 bits a channel and 20 in use: drop the
					 * sixteenths, and use their room for this blend */
					uint32_t out16 = rz >> 12 & 15;

					s = (row[w] - row[0]) * (16 - out16) +
					    (row[COLS + w] - row[COLS]) * out16;
				}
				l = sheen[((th + lamp) & 0xffff) >> 5] * gloss[i] * shine >> 16;
				R = ((uint32_t)(s >> 42) * inv >> 24) + l;
				G = ((uint32_t)(s >> 21 & 0x1fffff) * inv >> 24) + l;
				B = ((uint32_t)(s & 0x1fffff) * inv >> 24) + l;
				c = (R > 255 ? 255 : R) << 16 | (G > 255 ? 255 : G) << 8 |
				    (B > 255 ? 255 : B);
			}
			if (k < 256 && ga)
				c = blend(c, game[x], ga);
			if (k)
				c = blend(c, small ? small[y / 2 * SMALL + x / 2] :
					     cover[y * SIZE + x], k);
			out[x] = c;
		}
	}
}

void draw_card(uint32_t *px, int stride, int q, const uint32_t *card, int w, int h, int u0, int v0,
	       int a)
{
	for (int y = 0; y < h; y++) {
		const uint32_t *from = card + y * w;
		const int v = v0 + y, fv = SIZE - 1 - v, fu = SIZE - 1 - u0;
		uint32_t *to = q == 0 ? px + (size_t)v * stride + u0 : q == 1 ? px + (size_t)u0 * stride + fv :
			       q == 2 ? px + (size_t)fv * stride + fu : px + (size_t)fu * stride + v;
		const int step = q == 0 ? 1 : q == 1 ? stride : q == 2 ? -1 : -stride;

		if (!q && a >= 256)
			memcpy(to, from, w * 4);
		else if (a >= 256)
			for (int x = 0; x < w; x++)
				to[x * step] = from[x];
		else
			for (int x = 0; x < w; x++)
				to[x * step] = blend(to[x * step], from[x], a);
	}
}

/* 3x5, a row in three bits, from the top */
static const uint16_t font[] = {
	['0'] = 075557, ['1'] = 026227, ['2'] = 071747, ['3'] = 071717, ['4'] = 055711,
	['5'] = 074717, ['6'] = 074757, ['7'] = 071222, ['8'] = 075757, ['9'] = 075717,
	['A'] = 025755, ['B'] = 065656, ['C'] = 034443, ['D'] = 065556, ['E'] = 074647,
	['F'] = 074644, ['G'] = 034553, ['H'] = 055755, ['I'] = 072227, ['J'] = 011152,
	['K'] = 055655, ['L'] = 044447, ['M'] = 057755, ['N'] = 065555, ['O'] = 025552,
	['P'] = 065644, ['Q'] = 025563, ['R'] = 065655, ['S'] = 034216, ['T'] = 072222,
	['U'] = 055557, ['V'] = 055552, ['W'] = 055775, ['X'] = 055255, ['Y'] = 055222,
	['Z'] = 071247, ['.'] = 000002, ['-'] = 000700, ['_'] = 000007, ['>'] = 042124,
	[':'] = 002020, ['%'] = 051245, ['/'] = 011244, ['&'] = 025253, ['\''] = 022000,
	['!'] = 022202, [','] = 000024, ['+'] = 002720, ['?'] = 061202, ['('] = 012221, [')'] = 042224,
};

void draw_text(uint32_t *px, int stride, int x, int y, int scale, uint32_t rgb,
	       const char *s)
{
	for (; *s; s++, x += 4 * scale) {
		if (*s & 0x80) {	/* no letters for those */
			x -= 4 * scale;
			continue;
		}
		unsigned int c = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
		unsigned int g = c < sizeof(font) / sizeof(font[0]) ? font[c] : 0;

		for (int j = 0; j < 5 * scale; j++)
			for (int i = 0; i < 3 * scale; i++)
				if (g >> (14 - j / scale * 3 - i / scale) & 1 &&
				    x + i < SIZE && y + j < SIZE)
					px[(size_t)(y + j) * stride + x + i] = rgb;
	}
}
