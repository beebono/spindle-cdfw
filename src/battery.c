// SPDX-License-Identifier: GPL-2.0-or-later
#include <stdio.h>
#include <string.h>

#include "battery.h"
#include "scene.h"

#define GAUGE	"/sys/class/power_supply/sc27xx-fgu/capacity"
#define CHARGER	"/sys/class/power_supply/aw32257-0/status"
#define EVERY_US 2000000

static int level = -1, plugged;

/* A slice goes at 70, 50, 30 and 10 %. It is back a little above that, not to
 * flicker where the gauge wavers. */
static int level_of(int percent, int was)
{
	int n = 0;

	while (n < 4 && percent > 10 + 20 * n + (was >= 0 && n >= was ? 2 : 0))
		n++;
	return n;
}

int battery_step(int64_t t)
{
	static int64_t looked;
	const int old = level, was = plugged;
	char s[24] = "";
	int percent;
	FILE *f;

	if (looked && t - looked < EVERY_US)
		return 0;
	looked = t;
	f = fopen(GAUGE, "r");
	level = f && fscanf(f, "%d", &percent) == 1 ? level_of(percent, level) : -1;
	if (f)
		fclose(f);
	f = fopen(CHARGER, "r");
	if (f && !fgets(s, sizeof(s), f))
		s[0] = 0;
	if (f)
		fclose(f);
	/* "Full" until it tops it up again; without the cable it is "Not charging" */
	plugged = !strncmp(s, "Charging", 8) || !strncmp(s, "Full", 4);
	return level != old || plugged != was;
}

int battery_level(void) { return level; }
int battery_plugged(void) { return plugged; }

static void box(uint32_t *px, int stride, int x, int y, int w, int h, uint32_t c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			px[j * stride + i] = c;
}

void battery_draw(uint32_t *px, int stride, int x, int y)
{
	const uint32_t paper = rgb(.93f, .89f, .80f), red = rgb(.86f, .22f, .16f);
	const uint32_t c = level ? paper : red;
	const int w = BATTERY_WIDE - 6, h = BATTERY_TALL;

	if (level < 0)
		return;
	box(px, stride, x, y, w, 4, c);
	box(px, stride, x, y + h - 4, w, 4, c);
	box(px, stride, x, y, 4, h, c);
	box(px, stride, x + w - 4, y, 4, h, c);
	box(px, stride, x + w, y + 9, 6, h - 18, c);
	for (int i = 0; i < level; i++)
		box(px, stride, x + 8 + i * 12, y + 8, 8, h - 16, c);
}

void battery_bolt(uint32_t *px, int stride, int x, int y, int scale)
{
	static const char *const rows[BOLT_H] = {
		"....##.", "...##..", "..###..", ".###...", "######.", ".######",
		"...###.", "..###..", "..##...", ".##....", ".#.....",
	};

	for (int j = 0; j < BOLT_H; j++)
		for (int i = 0; i < BOLT_W; i++)
			if (rows[j][i] == '#')
				box(px, stride, x + i * scale, y + j * scale, scale, scale,
				    rgb(.95f, .66f, .18f));
}

void battery_corner(uint32_t *px, int stride, int quarter, int a)
{
	enum { SCALE = 3, W = BOLT_W * SCALE + 20, H = BOLT_H * SCALE + 16 };
	static uint32_t card[W * H];

	if (!card[0]) {
		box(card, W, 0, 0, W, H, rgb(.055f, .06f, .09f));
		battery_bolt(card, W, 10, 8, SCALE);
	}
	draw_card(px, stride, quarter, card, W, H, SIZE - W - 16, 16, a);
}
