// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Drawing by the CPU. Every pixel's distance and angle from the middle are
 * worked out once. The disc is stored by those two, as running sums along the
 * angle, so turning it is an offset and blurring it along its motion is one
 * subtraction, however far it turns in a frame.
 *
 * The art is a placeholder made here; no real cover or disc is in the repo.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"
#include "scene.h"

/* The disc's table is kept small: reading it is what a frame's time goes on. */
#define TURN	2048		/* columns: steps in a circle, a pixel at the rim */
#define WIDEST	256		/* the longest blur, 45 deg */
#define COLS	(TURN + WIDEST + 2)
#define RINGS	347		/* rows: pixels from the middle; the last is outside */
#define EDGE	344.f		/* the disc's radius, pixels: 60 mm */
#define MM	(EDGE / 60)

static uint64_t *discs[MAX_ART];	/* running sums, 21 bits a channel */
static uint8_t gloss[RINGS];
static uint8_t round_edge[RINGS];	/* rings to blend with the next one out */
static uint8_t sheen[TURN];
static uint32_t *where;		/* radius in 1/16 px << 16 | angle in 1/65536 turn */
static uint32_t *covers[MAX_ART], *uprights[MAX_ART];
static int cover_at = -1;	/* quarter turns "covers" are at */
static const struct art *arts;
static int n_art, doing;
static void (*in_parallel)(void (*job)(int y0, int y1));

static uint32_t rgb(float r, float g, float b)
{
#define B(v) (uint32_t)(fmaxf(0, fminf(1, v)) * 255 + .5f)
	return B(r) << 16 | B(g) << 8 | B(b);
#undef B
}

static float mix(float a, float b, float k) { return a + (b - a) * k; }
/* 1 inside, 0 outside, a pixel of edge; d in pixels */
static float in(float d) { return fmaxf(0, fminf(1, .5f - d)); }

typedef struct { float r, g, b; } col;
static col over(col a, col b, float k)
{
	return (col){ mix(a.r, b.r, k), mix(a.g, b.g, k), mix(a.b, b.b, k) };
}

static const col ink = { .055f, .06f, .09f };
static const struct { col paper, band, spot, bit; } palettes[] = {
	{ { .93f, .89f, .80f }, { .07f, .45f, .50f }, { .86f, .22f, .16f }, { .95f, .66f, .18f } },
	{ { .96f, .72f, .20f }, { .36f, .16f, .46f }, { .10f, .52f, .66f }, { .93f, .89f, .80f } },
	{ { .20f, .22f, .27f }, { .80f, .24f, .14f }, { .95f, .66f, .18f }, { .93f, .89f, .80f } },
	{ { .84f, .88f, .84f }, { .16f, .36f, .24f }, { .92f, .44f, .22f }, { .10f, .16f, .30f } },
};
#define PAL palettes[arts[doing].palette % 4]

/* One square a disc of the set, this one's filled. */
static col count(col c, float x, float y, float size)
{
	for (int i = 0; i < arts[doing].of; i++) {
		float d = fmaxf(fabsf(x), fabsf(y - i * size * 2.6f)) - size;

		if (arts[doing].of == 1 || i + 1 == arts[doing].number)
			c = over(c, PAL.bit, in(d));
		else
			c = over(c, PAL.bit, in(fabsf(d + 2) - 2));
	}
	return c;
}

/* The print: x and y in pixels from the middle. Lopsided, so that every turn
 * of it is seen. */
static col print(float x, float y)
{
	const col cream = PAL.paper, teal = PAL.band, red = PAL.spot;
	col c = cream;

	c = over(c, teal, in(y * .94f + x * .34f - 60) * in(-(y * .94f + x * .34f) - 40));
	c = over(c, red, in(hypotf(x - 150, y + 165) - 110));
	c = over(c, cream, in(fabsf(hypotf(x - 150, y + 165) - 78) - 3));
	for (int i = 0; i < 4; i++)	/* bars, where text would be */
		c = over(c, ink, in(fabsf(y - 170 - i * 26) - 6) *
			 in(fabsf(x + 40 + i * 14) - (130 - i * 24)));
	return count(c, x + 215, y + 95, 28);
}

static void make_disc(int y0, int y1)
{
	for (int i = y0 * RINGS / SIZE; i < y1 * RINGS / SIZE; i++) {
		uint64_t *row = discs[doing] + (size_t)i * COLS, one[TURN];
		float r = i;
		col back = { .02f, .022f, .03f };

		for (int k = 0; k < TURN; k++) {
			float a = k * 2 * (float)M_PI / TURN;
			col c = print(r * cosf(a), r * sinf(a));
			uint32_t v;

			/* from the rim in: bare edge, print, clear hub, hole */
			c = over(c, (col){ .50f, .52f, .56f }, in(58.5f * MM - r));
			c = over(c, (col){ .30f, .32f, .36f }, in(r - 21 * MM));
			c = over(c, (col){ .52f, .54f, .58f }, in(fabsf(r - 17 * MM) - 2));
			c = over(c, back, in(r - 7.5f * MM));
			c = over(c, back, in(EDGE - r));
			v = rgb(c.r, c.g, c.b);
			one[k] = (uint64_t)(v >> 16) << 42 | (uint64_t)(v >> 8 & 255) << 21 |
				 (v & 255);
		}
		row[0] = 0;
		for (int k = 1; k < COLS; k++)
			row[k] = row[k - 1] + one[(k - 1) % TURN];
		for (int k = 0; k < 6; k++) {
			const float at[] = { 7.5f * MM, 17 * MM - 2, 17 * MM + 2, 21 * MM,
					     58.5f * MM, EDGE };

			round_edge[i] |= fabsf(r + .5f - at[k]) < 1.6f && i < RINGS - 1;
		}
		gloss[i] = r > EDGE - 1 || r < 7.5f * MM ? 0 :
			   r < 21 * MM || r > 58.5f * MM ? 150 : 70;
	}
}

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

/* The cover: the disc's picture, squared off. */
static void make_cover(int y0, int y1)
{
	const col cream = PAL.paper, teal = PAL.band, red = PAL.spot;

	for (int y = y0; y < y1; y++)
		for (int x = 0; x < SIZE; x++) {
			float dx = x - (SIZE - 1) / 2.f, dy = y - (SIZE - 1) / 2.f;
			col c;

			c = over(teal, cream, in(-dy * .94f - dx * .34f + 40));
			c = over(c, red, in(hypotf(dx - 120, dy + 120) - 170));
			c = over(c, cream, in(fabsf(hypotf(dx - 120, dy + 120) - 125) - 4));
			c = count(c, dx + 250, dy + 250, 34);
			c = over(c, ink, in(300 - fmaxf(fabsf(dx), fabsf(dy)) + 48));
			uprights[doing][y * SIZE + x] = rgb(c.r, c.g, c.b);
		}
}

/* The title along the bottom, a line for every '|'. */
static void write_title(void)
{
	const char *p = arts[doing].title;
	/* dark on a light cover, light on a dark one */
	const uint32_t text = PAL.paper.g > .5f ? rgb(ink.r, ink.g, ink.b) : rgb(.97f, .95f, .90f);
	int lines = 1, y;

	for (const char *q = p; *q; q++)
		lines += *q == '|';
	for (y = SIZE - 50 - lines * 62; ; y += 62) {
		char part[40];
		int n = strcspn(p, "|");

		snprintf(part, sizeof(part), "%.*s", n, p);
		draw_text(uprights[doing], SIZE, 56, y, 9, text, part);
		if (!p[n])
			break;
		p += n + 1;
	}
}

static void *room(size_t n)
{
	void *p = aligned_alloc(64, (n + 63) & ~63ul);

	if (!p)
		abort();
	return p;
}

void draw_init(void (*run)(void (*job)(int y0, int y1)), const struct art *art, int n)
{
	in_parallel = run;
	arts = art;
	n_art = n;
	where = room(SIZE * SIZE * 4);
	for (int i = 0; i < TURN; i++) {
		/* two opposite wedges of light, as on any disc */
		float c = cosf(i * 2 * (float)M_PI / TURN);

		sheen[i] = lrintf(255 * powf(c * c, 24));
	}
	run(make_where);
	for (doing = 0; doing < n; doing++) {
		discs[doing] = room((size_t)RINGS * COLS * 8);
		covers[doing] = room(SIZE * SIZE * 4);
		uprights[doing] = room(SIZE * SIZE * 4);
		run(make_disc);
		run(make_cover);
		write_title();
	}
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

/* Screen row y of the game. "lines" keeps the two source lines between rows. */
struct lines { int y[2]; uint32_t px[2][1024]; };
static void game_row(int y, uint32_t *out, struct lines *l)
{
	uint32_t mixed[1024];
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
			source_line(y0 + i, l->px[(y0 + i) & 1]);
			l->y[(y0 + i) & 1] = y0 + i;
		}
	for (int x = 0; x < shown->w; x++)
		mixed[x] = blend(l->px[y0 & 1][x], l->px[(y0 + 1) & 1][x], by);
	memset(out, 0, left * 4);
	for (int x = 0; x < wide; x++)
		out[left + x] = blend(mixed[across[x].at], mixed[across[x].at + 1], across[x].by);
	memset(out + left + wide, 0, (SIZE - left - wide) * 4);
}

/* --- the picker --- */

static int quarter(void)
{
	return ((int)lrintf(conf.cover_turn / 90) % 4 + 4) % 4;
}

static void turn_covers(int y0, int y1)
{
	const uint32_t *from = uprights[doing];
	uint32_t *to = covers[doing];

	for (int y = y0; y < y1; y++)
		for (int x = 0; x < SIZE; x++) {
			const int fx = SIZE - 1 - x, fy = SIZE - 1 - y;
			const int sx[] = { x, y, fx, fy }, sy[] = { y, fx, fy, x };

			to[y * SIZE + x] = from[sy[cover_at] * SIZE + sx[cover_at]];
		}
}

void draw_ready(void)
{
	if (quarter() == cover_at)
		return;
	cover_at = quarter();
	for (doing = 0; doing < n_art; doing++)
		in_parallel(turn_covers);
}

void draw_to_cover(float x, float y, float *u, float *v)
{
	const float us[] = { x, y, -x, -y }, vs[] = { y, -x, -y, x };

	*u = us[quarter()];
	*v = vs[quarter()];
}

void draw_slide(const struct slide *s, uint32_t *px, int stride, int y0, int y1)
{
	const float xs[] = { s->u, -s->v, -s->u, s->v }, ys[] = { s->v, s->u, -s->v, -s->u };
	const int dx = lrintf(xs[quarter()]), dy = lrintf(ys[quarter()]);
	/* the other one comes in from where this one leaves */
	const int bx = dx ? dx - (dx > 0 ? 1 : -1) * (SIZE + GAP) : 0;
	const int by = dy ? dy - (dy > 0 ? 1 : -1) * (SIZE + GAP) : 0;
	const uint32_t back = rgb(.02f, .022f, .03f);

	for (int y = y0; y < y1; y++) {
		uint32_t *out = px + (size_t)y * stride;

		for (int x = 0; x < SIZE; x++)
			out[x] = back;
		for (int i = 0; i < 2; i++) {
			int n = i ? s->b : s->a, ox = i ? bx : dx, sy = y - (i ? by : dy);
			int from = ox > 0 ? ox : 0, to = ox < 0 ? SIZE + ox : SIZE;

			if (n >= 0 && sy >= 0 && sy < SIZE && to > from)
				memcpy(out + from, covers[n] + sy * SIZE + from - ox, (to - from) * 4);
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
	const uint64_t *disc = discs[f->art];
	const uint32_t *cover = covers[f->art];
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
				c = blend(c, cover[y * SIZE + x], k);
			out[x] = c;
		}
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
	[':'] = 002020, ['%'] = 051245, ['/'] = 011244,
};

void draw_text(uint32_t *px, int stride, int x, int y, int scale, uint32_t rgb,
	       const char *s)
{
	for (; *s; s++, x += 4 * scale) {
		unsigned int c = *s >= 'a' && *s <= 'z' ? *s - 32 : *s;
		unsigned int g = c < sizeof(font) / sizeof(font[0]) ? font[c] : 0;

		for (int j = 0; j < 5 * scale; j++)
			for (int i = 0; i < 3 * scale; i++)
				if (g >> (14 - j / scale * 3 - i / scale) & 1 &&
				    x + i < SIZE && y + j < SIZE)
					px[(size_t)(y + j) * stride + x + i] = rgb;
	}
}
