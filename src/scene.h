/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef SCENE_H
#define SCENE_H
#include <stdint.h>

#include "art.h"
#include "lid.h"

#define SIZE 720	/* the screen is square */

/* Everything that is a matter of feel. spin.conf and the on-screen panel set
 * these by name; the defaults and ranges are in scene.c. */
struct conf {
	struct lid_conf lid;
	float gear, predict, catch_ms;
	float coast_from, coast_ms;
	float latch_ms, latch_grip, seat, spin, spinup_ms, rumble, trail_ms;
	float reveal_end, soft, grow;
	float blur, shine;
	float cover_turn, close_ms, hold_ms, fade_ms;
	float wait_ms;
	float mode, shuffle, repeat, crossfade, cross_ms, off_ms, play_spin, dim, dim_s;
	float volume, phones, brightness, developer, game_rumble, swipe, flick, loose, build_up;
};
struct param {
	const char *name;
	float *v;
	float def, step, min, max;
	const char *help;
};
extern struct conf conf;
extern const struct param params[];
extern const int n_params;
void conf_defaults(void);
int conf_load(const char *path);	/* 0 if it was there */
int conf_save(const char *path);

/* What one frame looks like. */
struct frame {
	float turn;		/* the disc, deg clockwise on the screen */
	float turned;		/* how much of that since the last frame */
	float light;		/* the highlight's angle, deg clockwise */
	float scale;
	float cover;		/* the cover's radius, pixels; 0 is gone */
	float cover_a;		/* its opacity, 0..1 */
	float game;		/* the game's opacity, 0..1 */
	float rumble;		/* the vibration motor, 0..1 */
	float player;		/* how far it is in the player's place, 0..1 */
	const struct slot *art;	/* whose cover and disc */
	int still;		/* same as the last one: no need to draw */
};

/* The animation: the lid's motion in, frames out. */
struct scene {
	float turn, speed;	/* deg, deg/s */
	float lid_prev, behind;
	enum lid_state prev;
	int64_t t_prev, t_open, t_game;	/* t_game: its fade in began, or 0 */
	int ready;		/* set by the caller: there is a game to show */
	int music;		/* the caller's too: 0 no, 1 this disc has music and no game,
				 * 2 the same, and it is on show with the lid closed */
	int playing;		/* and it plays */
	int bare;		/* it was on show as the lid opened: no cover to lift */
	float idle, player;	/* deg/s while it plays */
	float game;
	float latched;		/* deg/s when the spindle caught it */
	int engaged, settled;
	float open_from;
	enum lid_state lit;	/* what the lamp was last placed by, */
	float lamp, astray;	/* where, deg, and how far off it still is */
};
void scene_init(struct scene *s, const struct lid *l, int64_t t);
/* The frame that is on the screen at time t; t_now is when the lid was read. */
void scene_frame(struct scene *s, const struct lid *l, int64_t t_now, int64_t t,
		 struct frame *f);

/* Drawing. Rows y0 to y1 of a SIZE x SIZE XRGB8888 picture. */
void draw_init(void (*run)(void (*job)(int y0, int y1)));
struct picture;
void draw_game(const struct picture *p);	/* what the game's part shows */
/* The covers of A and B (or NULL), slid by U or V pixels: right or down as the
 * covers are held. */
#define GAP 24		/* between two */
struct slide { const struct slot *a, *b; float u, v; };
void draw_slide(const struct slide *s, uint32_t *px, int stride, int y0, int y1);
/* A touch, from the screen's directions to the covers' */
void draw_to_cover(float x, float y, float *u, float *v);
void draw_rows(const struct frame *f, uint32_t *px, int stride, int y0, int y1);
/* W by H pixels, U0 and V0 from the top left as held; QUARTER turns clockwise;
 * A of 256 is how much it covers what is there */
void draw_card(uint32_t *px, int stride, int quarter, const uint32_t *card, int w, int h,
	       int u0, int v0, int a);
void draw_text(uint32_t *px, int stride, int x, int y, int scale, uint32_t rgb,
	       const char *s);
#endif
