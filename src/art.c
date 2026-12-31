// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 6000
#pragma GCC diagnostic ignored "-Wunused-function"	/* it is used in part */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include <stb/stb_image.h>
#pragma GCC diagnostic pop

#include "art.h"
#include "scene.h"
#include "tag.h"

#define SLOTS 10	/* about 9 MB each */
#define SMALLS 250	/* half a MB each */

uint8_t gloss[RINGS], round_edge[RINGS];

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER, rested = PTHREAD_COND_INITIALIZER;
/* under the lock */
static struct slot slots[SLOTS], blank;
static int focus[SLOTS], n_focus, busy;
static const struct art *arts;
static int n_arts;		/* that get a small cover: all, or the first so many */
static uint32_t *small[SMALLS];	/* by id, or NULL while not made */
static uint8_t pictured[SMALLS];	/* those are of the picture */
static unsigned int news;

/* the thread's own */
static float cosine[TURN], sine[TURN];
static uint32_t *upright, *spare_cover;

/* --- colours --- */

uint32_t rgb(float r, float g, float b)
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

static const col ink = { .055f, .06f, .09f }, back = { .02f, .022f, .03f };
static const struct palette { col paper, band, spot, bit; } palettes[] = {
	{ { .93f, .89f, .80f }, { .07f, .45f, .50f }, { .86f, .22f, .16f }, { .95f, .66f, .18f } },
	{ { .96f, .72f, .20f }, { .36f, .16f, .46f }, { .10f, .52f, .66f }, { .93f, .89f, .80f } },
	{ { .20f, .22f, .27f }, { .80f, .24f, .14f }, { .95f, .66f, .18f }, { .93f, .89f, .80f } },
	{ { .84f, .88f, .84f }, { .16f, .36f, .24f }, { .92f, .44f, .22f }, { .10f, .16f, .30f } },
};

static const struct palette *palette(const struct art *a)
{
	return &palettes[(unsigned int)a->palette % 4];
}

/* --- pictures from files --- */

struct image { int w, h; float *px; };	/* red, green, blue, alpha; times alpha */

/* The part of a picture from x, y, W by H pixels, scaled to w by h: every
 * pixel of it counts when it shrinks, and it is smooth when it grows. */
static void scale_line(const float *from, int stride, int n, float start, float span,
		       float *to, int to_stride, int m)
{
	float step = span / m, reach = fmaxf(1, step);

	for (int i = 0; i < m; i++) {
		float mid = start + (i + .5f) * step - .5f, sum = 0, v[4] = { 0 };

		for (int k = ceilf(mid - reach); k <= floorf(mid + reach); k++) {
			float w = 1 - fabsf(k - mid) / reach;
			const float *p = from + (size_t)(k < 0 ? 0 : k >= n ? n - 1 : k) * stride;

			for (int c = 0; c < 4; c++)
				v[c] += p[c] * w;
			sum += w;
		}
		for (int c = 0; c < 4; c++)
			to[(size_t)i * to_stride + c] = v[c] / sum;
	}
}

static struct image scaled(const uint8_t *px, int pw, int ph, float x, float y, float w, float h,
			   int tw, int th)
{
	struct image out = { tw, th, malloc((size_t)tw * th * 16) };
	int y0 = fmaxf(0, y - h / th - 2), y1 = fminf(ph, y + h + h / th + 2);
	float *line = malloc((size_t)pw * 16), *mid = malloc((size_t)tw * (y1 - y0) * 16);

	if (!out.px || !line || !mid)
		abort();
	for (int j = y0; j < y1; j++) {
		const uint8_t *p = px + (size_t)j * pw * 4;

		for (int i = 0; i < pw; i++, p += 4) {
			float a = p[3] / 255.f;

			line[i * 4] = p[0] / 255.f * a;
			line[i * 4 + 1] = p[1] / 255.f * a;
			line[i * 4 + 2] = p[2] / 255.f * a;
			line[i * 4 + 3] = a;
		}
		scale_line(line, 4, pw, x, w, mid + (size_t)(j - y0) * tw * 4, 4, tw);
	}
	for (int i = 0; i < tw; i++)
		scale_line(mid + i * 4, tw * 4, y1 - y0, y - y0, h, out.px + i * 4, tw * 4, th);
	free(line);
	free(mid);
	return out;
}

static uint8_t *load(const char *path, int *w, int *h)
{
	uint8_t *p = NULL;

	if (is_song(path)) {		/* the one in its tag */
		size_t n;
		uint8_t *in = tag_picture(path, &n);

		if (in)
			p = stbi_load_from_memory(in, n, w, h, NULL, 4);
		free(in);
	} else if (*path) {
		p = stbi_load(path, w, h, NULL, 4);
	}

	if (*path && !p)
		fprintf(stderr, "art: %s: %s\n", path, stbi_failure_reason());
	if (p && (*w < 16 || *h < 16)) {
		stbi_image_free(p);
		p = NULL;
	}
	return p;
}

/* The box's front. Nearly square ones fill the screen; others stand on their
 * own colour, darkened. */
static int cover_from(const char *path)
{
	int w, h, tw = SIZE, th = SIZE, left, top;
	uint8_t *p = load(path, &w, &h);
	struct image m, one;
	col ground;

	if (!p)
		return 0;
	if (w < h * 1.15f && h < w * 1.15f) {
		int side = w < h ? w : h;

		m = scaled(p, w, h, (w - side) / 2.f, (h - side) / 2.f, side, side, SIZE, SIZE);
	} else {
		if (w > h)
			th = SIZE * h / w > 16 ? SIZE * h / w : 16;
		else
			tw = SIZE * w / h > 16 ? SIZE * w / h : 16;
		m = scaled(p, w, h, 0, 0, w, h, tw, th);
	}
	one = scaled(p, w, h, 0, 0, w, h, 1, 1);
	ground = (col){ one.px[0] * .35f, one.px[1] * .35f, one.px[2] * .35f };
	free(one.px);
	stbi_image_free(p);
	left = (SIZE - tw) / 2;
	top = (SIZE - th) / 2;
	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) {
			const float *q = m.px + ((size_t)(y - top) * tw + x - left) * 4;
			col c = ground;

			if (x >= left && x < left + tw && y >= top && y < top + th)
				c = (col){ c.r * (1 - q[3]) + q[0], c.g * (1 - q[3]) + q[1],
					   c.b * (1 - q[3]) + q[2] };
			upright[y * SIZE + x] = rgb(c.r, c.g, c.b);
		}
	free(m.px);
	return 1;
}

/* Where the disc is in a picture of it: without the border a scan has, be that
 * see-through or of one colour. */
static void find_disc(const uint8_t *p, int w, int h, float *x, float *y, float *side)
{
	int c0[4], x0 = w, x1 = -1, y0 = h, y1 = -1, plain = 1, bw, bh;
	const uint8_t *corner[4] = { p, p + (w - 1) * 4, p + (size_t)(h - 1) * w * 4,
				     p + ((size_t)h * w - 1) * 4 };

	for (int c = 0; c < 4; c++) {
		c0[c] = corner[0][c];
		for (int i = 1; i < 4; i++)
			plain &= abs(corner[i][c] - c0[c]) < 24;
	}
	plain |= corner[0][3] < 8 && corner[1][3] < 8 && corner[2][3] < 8 && corner[3][3] < 8;
	for (int j = 0; plain && j < h; j++)
		for (int i = 0, n = 0; i < w; i++) {
			const uint8_t *q = p + ((size_t)j * w + i) * 4;
			int off = c0[3] < 8 ? q[3] > 40 :
				  abs(q[0] - c0[0]) + abs(q[1] - c0[1]) + abs(q[2] - c0[2]) > 60;

			n = off ? n + 1 : 0;
			if (n < 3)	/* a speck of dust is not the disc */
				continue;
			x0 = i - 2 < x0 ? i - 2 : x0;
			x1 = i > x1 ? i : x1;
			y0 = j < y0 ? j : y0;
			y1 = j;
		}
	bw = x1 - x0 + 1;
	bh = y1 - y0 + 1;
	if (plain && bw > w / 2 && bh > h / 2 && abs(bw - bh) <= (bw + bh) / 30) {
		*side = (bw + bh) / 2.f;
		*x = x0 + (bw - *side) / 2;
		*y = y0 + (bh - *side) / 2;
	} else {
		*side = w < h ? w : h;
		*x = (w - *side) / 2;
		*y = (h - *side) / 2;
	}
}

/* --- placeholders --- */

/* One square a disc of the set, this one's filled. */
static col count(const struct art *a, col c, float x, float y, float size)
{
	for (int i = 0; i < a->of; i++) {
		float d = fmaxf(fabsf(x), fabsf(y - i * size * 2.6f)) - size;

		if (a->of == 1 || i + 1 == a->number)
			c = over(c, palette(a)->bit, in(d));
		else
			c = over(c, palette(a)->bit, in(fabsf(d + 2) - 2));
	}
	return c;
}

/* The print: x and y in pixels from the middle. Lopsided, so that every turn
 * of it is seen. */
static col print(const struct art *a, float x, float y)
{
	const struct palette *p = palette(a);
	col c = p->paper;

	c = over(c, p->band, in(y * .94f + x * .34f - 60) * in(-(y * .94f + x * .34f) - 40));
	c = over(c, p->spot, in(hypotf(x - 150, y + 165) - 110));
	c = over(c, p->paper, in(fabsf(hypotf(x - 150, y + 165) - 78) - 3));
	for (int i = 0; i < 4; i++)	/* bars, where text would be */
		c = over(c, ink, in(fabsf(y - 170 - i * 26) - 6) *
			 in(fabsf(x + 40 + i * 14) - (130 - i * 24)));
	return count(a, c, x + 215, y + 95, 28);
}

/* The title in capitals, broken into lines of up to "wide"; how many. */
static int wrap(const char *title, char line[][32], int most, int wide)
{
	int n = 0, len = 0;

	line[0][0] = 0;
	while (*title) {
		int word = strcspn(title, " |"), use = word > wide ? wide : word;

		if (len && len + 1 + use > wide) {
			if (++n == most)
				return most + 1;
			len = 0;
		}
		if (len)
			line[n][len++] = ' ';
		memcpy(line[n] + len, title, use);
		len += use;
		line[n][len] = 0;
		title += use;
		if (*title == '|') {
			if (++n == most)
				return most + 1;
			line[n][len = 0] = 0;
		}
		if (use == word && *title)
			title++;
	}
	return n + 1;
}

/* The disc's picture, squared off, with the title along the bottom. */
static void cover_made(const struct art *a)
{
	const struct palette *p = palette(a);
	const uint32_t text = p->paper.g > .5f ? rgb(ink.r, ink.g, ink.b) : rgb(.97f, .95f, .90f);
	char line[6][32];
	char title[160], *dash;
	int size = 9, lines, bottom = SIZE - (a->of > 1 || a->as ? 74 : 50);	/* above the tag */

	snprintf(title, sizeof(title), "%s", a->title);
	while ((dash = strstr(title, " - "))) {	/* a line of its own */
		*dash = '|';
		memmove(dash + 1, dash + 3, strlen(dash + 3) + 1);
	}
	lines = wrap(title, line, 3, 16);

	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) {
			float dx = x - (SIZE - 1) / 2.f, dy = y - (SIZE - 1) / 2.f;
			col c;

			c = over(p->band, p->paper, in(-dy * .94f - dx * .34f + 40));
			c = over(c, p->spot, in(hypotf(dx - 120, dy + 120) - 170));
			c = over(c, p->paper, in(fabsf(hypotf(dx - 120, dy + 120) - 125) - 4));
			c = over(c, ink, in(300 - fmaxf(fabsf(dx), fabsf(dy)) + 48));
			upright[y * SIZE + x] = rgb(c.r, c.g, c.b);
		}
	if (lines > 3) {
		size = 6;
		lines = wrap(title, line, 4, 25);
		if (lines > 4)
			lines = 4;
	}
	for (int i = 0; i < lines; i++)
		draw_text(upright, SIZE, 56, bottom - (lines - i) * size * 7, size, text, line[i]);
}

/* --- making a slot --- */

/* What it says on a cover, as "DISC 2" on a set's; how long that is. */
static int words(const struct art *a, char s[16])
{
	const int n = a->says % 100;

	*s = 0;
	if (a->of > 1)
		return snprintf(s, 16, a->as == MULTI ? "MULTIDISC %d" : a->as == SWAP ? "SWAP DISC %d" :
				"DISC %d", n);
	return a->as ? snprintf(s, 16, "%s", a->as == MULTI ? "MULTIDISC" : "SWAP") : 0;
}

/* That at the bottom right of a cover "side" a side and turned already. It hides all of the
 * one that was there: see same_cover. */
static void tag(uint32_t *px, int side, const struct art *a, int q)
{
	const int k = side / SMALL, h = 29 * k, gap = 14 * k;
	uint32_t plate[58 * 320];
	char text[16];
	int w;

	w = words(a, text);
	if (!w)
		return;
	w = (w * 12 + 13) * k;
	for (int i = 0; i < w * h; i++)
		plate[i] = rgb(ink.r, ink.g, ink.b);
	draw_text(plate, w, 8 * k, 7 * k, 3 * k, rgb(.97f, .95f, .90f), text);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const int u = side - gap - w + x, v = side - gap - h + y;
			const int fu = side - 1 - u, fv = side - 1 - v;
			const int tx[] = { u, fv, fu, v }, ty[] = { v, u, fv, fu };

			px[ty[q] * side + tx[q]] = plate[y * w + x];
		}
}

/* A's can be made from B's: the same picture, with a tag that A's hides, if any. */
static int same_cover(const struct art *a, const struct art *b)
{
	char s[16];

	return *a->cover && !strcmp(a->cover, b->cover) && words(b, s) <= words(a, s);
}

/* On the thread; only it changes the slots and the small ones while it is busy. */
static void make_cover(struct slot *s, const struct art *a, int q)
{
	for (int i = 0; i < SLOTS && *a->cover; i++)
		if (&slots[i] != s && slots[i].id >= 0 && slots[i].has_cover &&
		    slots[i].pictured && same_cover(a, &arts[slots[i].id])) {
			memcpy(s->cover, slots[i].cover, SIZE * SIZE * 4);
			s->pictured = 1;
			tag(s->cover, SIZE, a, q);
			return;
		}
	s->pictured = cover_from(a->cover);
	if (!s->pictured)
		cover_made(a);
	for (int y = 0; y < SIZE; y++)
		for (int x = 0; x < SIZE; x++) {
			const int fx = SIZE - 1 - x, fy = SIZE - 1 - y;
			const int sx[] = { x, y, fx, fy }, sy[] = { y, fx, fy, x };

			s->cover[y * SIZE + x] = upright[sy[q] * SIZE + sx[q]];
		}
	tag(s->cover, SIZE, a, q);
}

static void make_disc(struct slot *s, const struct art *a)
{
	const col bare = { .50f, .52f, .56f };
	struct image m = { 0 };
	int w, h;
	uint8_t *p = load(a->label, &w, &h);

	if (p) {
		float x, y, side;

		if (strcmp(a->label, a->cover)) {
			find_disc(p, w, h, &x, &y, &side);
		} else {		/* an album's, cut round */
			side = w < h ? w : h;
			x = (w - side) / 2;
			y = (h - side) / 2;
		}
		m = scaled(p, w, h, x, y, side, side, 2 * EDGE, 2 * EDGE);
		stbi_image_free(p);
	}
	for (int i = 0; i < RINGS; i++) {
		uint64_t *row = s->disc + (size_t)i * COLS, one[TURN];
		float r = i;

		for (int k = 0; k < TURN; k++) {
			float x = r * cosine[k], y = r * sine[k];
			uint32_t v;
			col c;

			if (m.px) {
				float u = fmaxf(0, fminf(m.w - 1.001f, x + EDGE - .5f));
				float t = fmaxf(0, fminf(m.h - 1.001f, y + EDGE - .5f)), q[4];
				const float *o = m.px + ((size_t)t * m.w + (int)u) * 4;

				u -= (int)u;
				t -= (int)t;
				for (int n = 0; n < 4; n++)
					q[n] = mix(mix(o[n], o[n + 4], u),
						   mix(o[n + m.w * 4], o[n + m.w * 4 + 4], u), t);
				c = (col){ bare.r * (1 - q[3]) + q[0], bare.g * (1 - q[3]) + q[1],
					   bare.b * (1 - q[3]) + q[2] };
			} else {
				/* from the rim in: bare edge, print, clear hub */
				c = print(a, x, y);
				c = over(c, bare, in(58.5f * MM - r));
				c = over(c, (col){ .30f, .32f, .36f }, in(r - 21 * MM));
				c = over(c, (col){ .52f, .54f, .58f }, in(fabsf(r - 17 * MM) - 2));
			}
			c = over(c, back, in(r - 7.5f * MM));	/* the hole */
			c = over(c, back, in(EDGE - r));
			v = rgb(c.r, c.g, c.b);
			one[k] = (uint64_t)(v >> 16) << 42 | (uint64_t)(v >> 8 & 255) << 21 |
				 (v & 255);
		}
		row[0] = 0;
		for (int k = 1; k < COLS; k++)
			row[k] = row[k - 1] + one[(k - 1) % TURN];
	}
	free(m.px);
}

static void *room(size_t n)
{
	void *p = aligned_alloc(64, (n + 63) & ~63ul);

	if (!p)
		abort();
	return p;
}

static void fill(struct slot *s)
{
	s->id = -1;
	s->cover = room(SIZE * SIZE * 4);
	s->disc = room((size_t)RINGS * COLS * 8);
}

int art_quarter(void)
{
	return ((int)lrintf(conf.cover_turn / 90) % 4 + 4) % 4;
}

/* The most urgent thing to do, with the lock held: covers near by come before
 * the discs behind them. */
static struct slot *next_job(int *disc)
{
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < n_focus; i++) {
			struct slot *s = NULL, *spare = NULL;

			for (int k = 0; k < SLOTS && !s; k++) {
				int kept = 0;

				if (slots[k].id == focus[i])
					s = &slots[k];
				for (int j = 0; j < n_focus; j++)
					kept |= slots[k].id == focus[j];
				if (!kept)
					spare = &slots[k];
			}
			if (!s && spare) {
				s = spare;
				s->id = focus[i];
				s->has_cover = s->has_disc = 0;
			}
			if (!s)
				continue;
			*disc = s->has_cover;
			if (!s->has_cover || (!s->has_disc && (pass || !i)))
				return s;
		}
	return NULL;
}

/* The nearest one without a small cover, once all else is done; or -1. */
static int next_small(void)
{
	int from = n_focus ? focus[0] : 0;

	for (int d = 0; d < n_arts; d++) {
		if (from + d < n_arts && !small[from + d])
			return from + d;
		if (from - d >= 0 && from - d < n_arts && !small[from - d])
			return from - d;
	}
	return -1;
}

static uint32_t *shrunk(const uint32_t *cover)
{
	uint32_t *out = room(SMALL * SMALL * 4);

	for (int y = 0; y < SMALL; y++)
		for (int x = 0; x < SMALL; x++) {
			const uint32_t *p = cover + 2 * y * SIZE + 2 * x;

			out[y * SMALL + x] = (p[0] >> 2 & 0x3f3f3f) + (p[1] >> 2 & 0x3f3f3f) +
					     (p[SIZE] >> 2 & 0x3f3f3f) + (p[SIZE + 1] >> 2 & 0x3f3f3f);
		}
	return out;
}

/* A small cover from that of another disc of the set, or NULL. */
static uint32_t *small_alike(const struct art *a, int q)
{
	for (int i = 0; i < n_arts; i++)
		if (small[i] && pictured[i] && same_cover(a, &arts[i])) {
			uint32_t *out = room(SMALL * SMALL * 4);

			memcpy(out, small[i], SMALL * SMALL * 4);
			tag(out, SMALL, a, q);
			return out;
		}
	return NULL;
}

static void *work(void *arg)
{
	(void)arg;
	setpriority(PRIO_PROCESS, gettid(), 5);
	pthread_mutex_lock(&lock);
	for (;;) {
		int disc, q = art_quarter();
		struct slot *s = next_job(&disc);
		struct art a;

		if (!s && next_small() >= 0) {
			struct slot own = { .cover = spare_cover };
			int id = next_small();
			uint32_t *made;

			busy = 1;
			a = arts[id];
			made = small_alike(&a, q);
			own.pictured = !!made;
			pthread_mutex_unlock(&lock);
			if (!made) {
				make_cover(&own, &a, q);
				made = shrunk(own.cover);
			}
			pthread_mutex_lock(&lock);
			small[id] = made;
			pictured[id] = own.pictured;
			continue;
		}
		if (!s) {
			busy = 0;
			pthread_cond_signal(&rested);
			pthread_cond_wait(&changed, &lock);
			continue;
		}
		busy = 1;
		a = arts[s->id];
		pthread_mutex_unlock(&lock);
		uint32_t *made = NULL;

		if (disc) {
			make_disc(s, &a);
		} else {
			make_cover(s, &a, q);
			made = shrunk(s->cover);
		}
		pthread_mutex_lock(&lock);
		if (made && s->id < n_arts && !small[s->id]) {
			small[s->id] = made;
			pictured[s->id] = s->pictured;
		} else {
			free(made);
		}
		/* the slot is this one's still: only this thread gives them away */
		if (disc)
			s->has_disc = 1;
		else
			s->has_cover = 1;
		news++;
	}
	return NULL;
}

void art_start(void)
{
	static const struct art nothing = { "", 2, 1, 0, 1, PLAIN, "", "" };
	pthread_t th;

	for (int i = 0; i < TURN; i++) {
		cosine[i] = cosf(i * 2 * (float)M_PI / TURN);
		sine[i] = sinf(i * 2 * (float)M_PI / TURN);
	}
	for (int i = 0; i < RINGS; i++) {
		const float at[] = { 7.5f * MM, 17 * MM - 2, 17 * MM + 2, 21 * MM, 58.5f * MM, EDGE };

		for (int k = 0; k < 6; k++)
			round_edge[i] |= fabsf(i + .5f - at[k]) < 1.6f && i < RINGS - 1;
		gloss[i] = i > EDGE - 1 || i < 7.5f * MM ? 0 :
			   i < 21 * MM || i > 58.5f * MM ? 150 : 70;
	}
	upright = room(SIZE * SIZE * 4);
	spare_cover = room(SIZE * SIZE * 4);
	for (int i = 0; i < SLOTS; i++)
		fill(&slots[i]);
	fill(&blank);
	make_cover(&blank, &nothing, 0);
	make_disc(&blank, &nothing);
	blank.has_cover = blank.has_disc = 1;
	pthread_create(&th, NULL, work, NULL);
}

void art_set(const struct art *a, int n)
{
	pthread_mutex_lock(&lock);
	n_focus = n_arts = 0;
	while (busy)		/* at most one picture's time */
		pthread_cond_wait(&rested, &lock);
	arts = a;
	n_arts = n < SMALLS ? n : SMALLS;
	for (int i = 0; i < SMALLS; i++) {
		free(small[i]);
		small[i] = NULL;
	}
	for (int i = 0; i < SLOTS; i++)
		slots[i].id = -1;
	news++;
	pthread_mutex_unlock(&lock);
}

void art_focus(const int *ids, int n)
{
	int same;

	pthread_mutex_lock(&lock);
	n = n < SLOTS - 1 ? n : SLOTS - 1;
	same = n == n_focus && !memcmp(ids, focus, n * sizeof(*ids));
	if (!same) {
		memcpy(focus, ids, n * sizeof(*ids));
		n_focus = n;
		pthread_cond_signal(&changed);
	}
	pthread_mutex_unlock(&lock);
}

const struct slot *art_get(int id)
{
	static struct slot seen[4];	/* what of it is ready, as of now */
	static int turn;
	struct slot *out = &seen[turn++ & 3];

	*out = blank;
	out->small = NULL;
	pthread_mutex_lock(&lock);
	if (id >= 0 && id < SMALLS)
		out->small = small[id];
	for (int i = 0; i < SLOTS && id >= 0; i++)
		if (slots[i].id == id) {
			if (slots[i].has_cover) {
				out->cover = slots[i].cover;
				out->small = NULL;
			}
			if (slots[i].has_disc)
				out->disc = slots[i].disc;
		}
	pthread_mutex_unlock(&lock);
	return out;
}

unsigned int art_news(void)
{
	unsigned int n;

	pthread_mutex_lock(&lock);
	n = news;
	pthread_mutex_unlock(&lock);
	return n;
}
