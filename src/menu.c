// SPDX-License-Identifier: GPL-2.0-or-later
#include <linux/input.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "menu.h"

#define WIDE	560
#define ROW	92
#define PAD	24
/* The kernel names these by the letters on them: A is on the right, B below. */
#define CROSS	BTN_B
#define CIRCLE	BTN_A

#define HOLD_US	1000000		/* to restart: it loses the place in the game */

static const struct { const char *label; float *v; } rows[] = {
	{ "VOLUME", &conf.volume },
	{ "BRIGHTNESS", &conf.brightness },
	{ "GAME RUMBLE", &conf.game_rumble },
	{ "DISC RUMBLE", &conf.rumble },
};
#define ROWS	(int)(sizeof(rows) / sizeof(rows[0]))

static int shown, chosen, can_restart, restart;
static int held;		/* the way: -1 or 1, or 0 */
static int64_t since, again;	/* held since, and when it counts as pressed again */
static int touching;
static float touch_u, touch_from;
static int64_t buzz_to;
static float buzz;

static int all(void) { return conf.developer >= .5f; }
static int settings(void) { return all() ? n_params : ROWS; }
static int count(void) { return settings() + can_restart; }

static const struct param *setting(int row)
{
	if (all())
		return &params[row];
	for (int i = 0; i < n_params; i++)
		if (params[i].v == rows[row].v)
			return &params[i];
	return &params[0];	/* not reached */
}

int menu_shown(void) { return shown; }
int menu_busy(void) { return shown && held; }

void menu_shut(void)
{
	shown = held = touching = 0;
	buzz_to = 0;
}

void menu_toggle(void)
{
	int was = shown;

	menu_shut();
	shown = !was;
	if (!all())
		chosen = 0;
}

static void set(const struct param *p, float v, int64_t t)
{
	const float old = *p->v;

	conf_change(p, v);
	if (*p->v != old && (p->v == &conf.rumble || p->v == &conf.game_rumble)) {
		buzz = *p->v;
		buzz_to = t + 250000;
	}
}

static void nudge(int64_t t)
{
	const struct param *p = setting(chosen);

	set(p, *p->v + held * p->step, t);
}

void menu_key(int code, int down, int64_t t)
{
	int way = code == BTN_DPAD_RIGHT || code == BTN_TR2 ? 1 :
		  code == BTN_DPAD_LEFT || code == BTN_TL2 ? -1 : 0;

	if (!shown || touching)
		return;
	if (code == CROSS && chosen == settings())
		way = 1;
	if (!down) {
		if (way == held)
			held = 0;
		return;
	}
	if (code == BTN_DPAD_UP || code == BTN_TL || code == BTN_DPAD_DOWN || code == BTN_TR) {
		chosen += code == BTN_DPAD_UP || code == BTN_TL ? count() - 1 : 1;
		chosen %= count();
		held = 0;
	} else if (way) {
		held = way;
		since = t;
		again = t + 400000;
		if (chosen < settings())
			nudge(t);
	} else if (code == CIRCLE) {
		menu_shut();
	} else if (code == BTN_START && all() && chosen < settings()) {
		set(setting(chosen), setting(chosen)->def, t);
	}
}

void menu_touch(float u, float v, int down, int64_t t)
{
	const float top = PAD - (count() * ROW + 2 * PAD) / 2.f;

	if (!shown || all())
		return;
	if (!down) {
		touching = held = 0;
		return;
	}
	if (!touching) {
		int row = floorf((v - top) / ROW);

		if (fabsf(u) > WIDE / 2 || row < 0 || row >= count())
			return;
		touching = 1;
		chosen = row;
		touch_u = u;
		held = row == ROWS;
		since = t;
		if (row < ROWS)
			touch_from = *setting(row)->v;
	} else if (chosen < ROWS) {
		/* by how far, not to where: a touch alone must not make it loud */
		const struct param *p = setting(chosen);
		float to = touch_from + (u - touch_u) / (WIDE - 2 * PAD) * p->max;

		set(p, roundf(to / p->step) * p->step, t);
	}
}

int menu_step(int game, int64_t t)
{
	int now;

	can_restart = game;
	if (chosen >= count()) {
		chosen = 0;
		held = 0;
	}
	if (shown && held && chosen < settings() && !touching && t >= again) {
		again = t + 90000;
		nudge(t);
	}
	restart = shown && held > 0 && chosen == settings() ? fminf(1, (float)(t - since) / HOLD_US) * 1000 : 0;
	now = restart >= 1000;
	if (now)
		menu_shut();
	return now;
}

float menu_buzz(int64_t t)
{
	return t < buzz_to ? buzz : 0;
}

/* --- its looks --- */

static uint32_t card[SIZE * SIZE];
static int wide, tall;

static void box(int x, int y, int w, int h, uint32_t c)
{
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			card[j * wide + i] = c;
}

static void draw_list(void)
{
	const int pitch = (SIZE - 30) / (n_params + 1);
	char s[40];

	wide = 360;
	tall = 20 + (n_params + 1) * pitch;
	box(0, 0, wide, tall, 0x10121a);
	for (int i = 0; i < n_params; i++) {
		snprintf(s, sizeof(s), "%c%-11s%7g%s", i == chosen ? '>' : ' ', params[i].name,
			 *params[i].v, *params[i].v == params[i].def ? "" : " :");
		draw_text(card, wide, 12, 12 + i * pitch, 3, i == chosen ? 0xffd060 : 0xc0c0c8, s);
	}
	if (can_restart)
		draw_text(card, wide, 12, 12 + n_params * pitch, 3,
			  chosen == n_params ? 0xffd060 : 0xc0c0c8,
			  chosen == n_params ? ">restart game: hold" : " restart game");
}

static void draw_menu(void)
{
	/* the placeholder covers' colours */
	const uint32_t ink = rgb(.055f, .06f, .09f), lit = rgb(.11f, .12f, .17f);
	const uint32_t paper = rgb(.93f, .89f, .80f), dull = rgb(.50f, .49f, .47f);
	const uint32_t bright = rgb(.95f, .66f, .18f), off = rgb(.20f, .22f, .27f);
	const uint32_t red = rgb(.86f, .22f, .16f);
	const int len = WIDE - 2 * PAD;

	wide = WIDE;
	tall = count() * ROW + 2 * PAD;
	box(0, 0, wide, tall, ink);
	for (int i = 0; i < count(); i++) {
		const int y = PAD + i * ROW, on = i == chosen;

		if (on) {
			box(0, y, wide, ROW, lit);
			box(0, y, 8, ROW, i == ROWS ? red : bright);
		}
		draw_text(card, wide, PAD, y + 16, 6, on ? paper : dull,
			  i == ROWS ? "RESTART GAME" : rows[i].label);
		if (i == ROWS) {
			box(PAD, y + 60, len, 14, off);
			box(PAD, y + 60, len * restart / 1000, 14, red);
			if (on)
				draw_text(card, wide, WIDE - PAD - 4 * 4 * 5 + 5, y + 21, 5, dull, "HOLD");
		} else {
			const struct param *p = setting(i);
			const int n = lrintf(p->max / p->step), full = lrintf(*p->v / p->step);

			for (int k = 0; k < n; k++) {
				int a = k * (len + 4) / n, b = (k + 1) * (len + 4) / n - 4;

				box(PAD + a, y + 60, b - a, 14, k >= full ? off : on ? bright : dull);
			}
			if (!full)
				draw_text(card, wide, WIDE - PAD - 3 * 4 * 5 + 5, y + 21, 5, dull, "OFF");
		}
	}
}

void menu_draw(uint32_t *px, int stride, int q)
{
	static struct { float v[64]; int chosen, count, restart, all; } drawn, now;
	int u0, v0;

	for (int i = 0; i < n_params && i < 64; i++)
		now.v[i] = *params[i].v;
	now.chosen = chosen;
	now.count = count();
	now.restart = restart;
	now.all = all();
	if (!wide || memcmp(&now, &drawn, sizeof(now))) {
		drawn = now;
		all() ? draw_list() : draw_menu();
	}
	u0 = all() ? 48 : (SIZE - wide) / 2;
	v0 = all() ? 8 : (SIZE - tall) / 2;
	for (int y = 0; y < tall; y++) {
		const uint32_t *from = card + y * wide;
		const int v = v0 + y, fv = SIZE - 1 - v, fu = SIZE - 1 - u0;

		if (!q)
			memcpy(px + (size_t)v * stride + u0, from, wide * 4);
		else if (q == 1)
			for (int x = 0; x < wide; x++)
				px[(size_t)(u0 + x) * stride + fv] = from[x];
		else if (q == 2)
			for (int x = 0; x < wide; x++)
				px[(size_t)fv * stride + fu - x] = from[x];
		else
			for (int x = 0; x < wide; x++)
				px[(size_t)(fu - x) * stride + v] = from[x];
	}
}
