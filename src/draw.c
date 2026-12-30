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
#include <stdlib.h>
#include <string.h>

#include "scene.h"

/* The disc's table is kept small: reading it is what a frame's time goes on. */
#define TURN	2048		/* columns: steps in a circle, a pixel at the rim */
#define WIDEST	256		/* the longest blur, 45 deg */
#define COLS	(TURN + WIDEST + 2)
#define RINGS	347		/* rows: pixels from the middle; the last is outside */
#define EDGE	344.f		/* the disc's radius, pixels: 60 mm */
#define MM	(EDGE / 60)

static uint64_t *disc;		/* running sums, 21 bits a channel */
static uint8_t gloss[RINGS];
static uint8_t round_edge[RINGS];	/* rings to blend with the next one out */
static uint8_t sheen[TURN];
static uint32_t *where;		/* radius in 1/16 px << 16 | angle in 1/65536 turn */
static uint32_t *cover, *upright, *game;
static int cover_at = -1;	/* quarter turns "cover" is at */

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

static const col ink = { .055f, .06f, .09f }, cream = { .93f, .89f, .80f },
	red = { .86f, .22f, .16f }, teal = { .07f, .45f, .50f }, amber = { .95f, .66f, .18f };

/* The print: x and y in pixels from the middle. Lopsided, so that every turn
 * of it is seen. */
static col print(float x, float y)
{
	col c = cream;

	c = over(c, teal, in(y * .94f + x * .34f - 60) * in(-(y * .94f + x * .34f) - 40));
	c = over(c, red, in(hypotf(x - 150, y + 165) - 110));
	c = over(c, cream, in(fabsf(hypotf(x - 150, y + 165) - 78) - 3));
	for (int i = 0; i < 4; i++)	/* bars, where text would be */
		c = over(c, ink, in(fabsf(y - 170 - i * 26) - 6) *
			 in(fabsf(x + 40 + i * 14) - (130 - i * 24)));
	c = over(c, amber, in(fabsf(x + 215) - 34) * in(fabsf(y + 95) - 34));
	return c;
}

static void make_disc(int y0, int y1)
{
	for (int i = y0 * RINGS / SIZE; i < y1 * RINGS / SIZE; i++) {
		uint64_t *row = disc + (size_t)i * COLS, one[TURN];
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

static void make_rest(int y0, int y1)
{
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < SIZE; x++) {
			float dx = x - (SIZE - 1) / 2.f, dy = y - (SIZE - 1) / 2.f;
			float a = atan2f(dy, dx) / (2 * (float)M_PI);
			uint32_t *w = &where[y * SIZE + x];
			col c;

			*w = (uint32_t)(hypotf(dx, dy) * 16 + .5f) << 16 |
			     ((int)lrintf(a * 65536) & 0xffff);

			/* the cover: the same picture, squared off */
			c = over(teal, cream, in(-dy * .94f - dx * .34f + 40));
			c = over(c, red, in(hypotf(dx - 120, dy + 120) - 170));
			c = over(c, cream, in(fabsf(hypotf(dx - 120, dy + 120) - 125) - 4));
			for (int i = 0; i < 3; i++)
				c = over(c, ink, in(fabsf(dy - 215 - i * 36) - 9) *
					 in(fabsf(dx + 100 + i * 25) - (190 - i * 25)));
			c = over(c, amber, in(fabsf(dx + 250) - 50) * in(fabsf(dy + 250) - 50));
			c = over(c, ink, in(300 - fmaxf(fabsf(dx), fabsf(dy)) + 48));
			upright[y * SIZE + x] = rgb(c.r, c.g, c.b);

			/* the game: a 4:3 stand-in */
			float k = (fabsf(dy) < 270) * (1 - hypotf(dx, dy) / 900);

			game[y * SIZE + x] = rgb(.10f * k, .16f * k, .30f * k);
		}
}

void draw_init(void (*run)(void (*job)(int y0, int y1)))
{
	disc = aligned_alloc(64, ((size_t)RINGS * COLS * 8 + 63) & ~63ul);
	where = malloc(SIZE * SIZE * 4);
	cover = malloc(SIZE * SIZE * 4);
	upright = malloc(SIZE * SIZE * 4);
	game = malloc(SIZE * SIZE * 4);
	if (!disc || !where || !cover || !upright || !game)
		abort();
	for (int i = 0; i < TURN; i++) {
		/* two opposite wedges of light, as on any disc */
		float c = cosf(i * 2 * (float)M_PI / TURN);

		sheen[i] = lrintf(255 * powf(c * c, 24));
	}
	run(make_disc);
	run(make_rest);
	draw_text(game, SIZE, 268, 340, 10, 0x8090b0, "GAME");
}

/* a to b by k of 256 */
static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t k)
{
	uint32_t rb = a & 0xff00ff, g = a & 0x00ff00;

	rb += (((b & 0xff00ff) - rb) * k) >> 8;
	g += (((b & 0x00ff00) - g) * k) >> 8;
	return (rb & 0xff00ff) | (g & 0x00ff00);
}

void draw_ready(void)
{
	int q = ((int)lrintf(conf.cover_turn / 90) % 4 + 4) % 4;

	if (q == cover_at)
		return;
	cover_at = q;
	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) {
			const int fx = SIZE - 1 - x, fy = SIZE - 1 - y;
			const int sx[] = { x, y, fx, fy }, sy[] = { y, fx, fy, x };

			cover[y * SIZE + x] = upright[sy[q] * SIZE + sx[q]];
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

	for (int y = y0; y < y1; y++) {
		const uint32_t *wh = where + y * SIZE;
		uint32_t *out = px + (size_t)y * stride;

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
				c = blend(c, game[y * SIZE + x], ga);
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
