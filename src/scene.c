// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * M3: how the lid's motion becomes the disc's, and every knob on that.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "juke.h"
#include "scene.h"

struct conf conf;

const struct param params[] = {
	{ "gear", &conf.gear, 3, .25, -8, 8,
	  "deg the disc turns on the screen per deg of lid; -1 holds it still in the room" },
	{ "predict", &conf.predict, 1, .1, 0, 2,
	  "share of the display's delay made up for by looking ahead" },
	{ "catch_ms", &conf.catch_ms, 30, 10, 0, 200,
	  "time to blend in what the lid turned before the hall switch reported" },
	{ "coast_from", &conf.coast_from, .6, .05, 0, 1,
	  "share of the travel past which the disc can run on by itself; 1: only when open" },
	{ "coast_ms", &conf.coast_ms, 600, 50, 50, 5000,
	  "how slowly it then loses the speed the lid gave it" },
	{ "latch_ms", &conf.latch_ms, 120, 10, 1, 600,
	  "once open: the spindle's catch, before the motor starts" },
	{ "latch_grip", &conf.latch_grip, .65, .05, 0, 1,
	  "share of the disc's speed that the catch takes" },
	{ "seat", &conf.seat, .025, .005, 0, .1, "how far the disc drops as it seats" },
	{ "spin", &conf.spin, 6, .5, 0, 8, "turns a second at the motor's full speed" },
	{ "spinup_ms", &conf.spinup_ms, 900, 50, 20, 3000, "time to get to that" },
	{ "rumble", &conf.rumble, .7, .1, 0, 1,
	  "vibration as the motor spins up; 0: none" },
	{ "trail_ms", &conf.trail_ms, 2300, 100, 1, 5000,
	  "its fade once the game comes, as if still spinning in there" },
	{ "reveal_end", &conf.reveal_end, .7, .05, .1, 1,
	  "share of the travel at which the cover is gone" },
	{ "soft", &conf.soft, 16, 4, 1, 120, "the shrinking cover's edge, pixels" },
	{ "grow", &conf.grow, .06, .02, 0, .4, "how much the disc grows on the way" },
	{ "blur", &conf.blur, .5, .1, 0, 1, "motion blur: share of a frame's turn" },
	{ "shine", &conf.shine, .6, .1, 0, 1, "the highlight, which stays put in the room" },
	{ "cover_turn", &conf.cover_turn, 90, 90, 0, 270,
	  "turns the cover, deg clockwise; 90 is upright with the closed lid" },
	{ "close_ms", &conf.close_ms, 80, 10, 1, 500, "the cover's return on closing" },
	{ "hold_ms", &conf.hold_ms, 750, 50, 0, 10000, "disc on show once open" },
	{ "fade_ms", &conf.fade_ms, 300, 50, 1, 2000, "then its fade to the game" },
	{ "travel", &conf.lid.travel, 85, 1, 45, 120, "the lid's full travel, deg" },
	{ "open_at", &conf.lid.open_at, .8, .05, .5, 1,
	  "share of the travel past which a stop counts as open" },
	{ "moving", &conf.lid.moving, 10, 5, 2, 100,
	  "deg/s that counts as motion before the hall's report" },
	{ "back_ms", &conf.lid.back_ms, 300, 50, 0, 600, "how far back to look for it" },
	{ "quiet", &conf.lid.quiet, .1, .05, .02, .9, "share of the top speed that is a stop" },
	{ "quiet_ms", &conf.lid.quiet_ms, 40, 10, 0, 200, "for this long" },
	{ "canned_ms", &conf.lid.canned_ms, 350, 50, 50, 1000,
	  "a made-up opening's length, if the gyro is silent" },
	{ "volume", &conf.volume, 5, 1, 0, 17, "0 is silent, 3 dB a step; also the volume keys" },
	{ "phones", &conf.phones, 5, 1, 0, 17, "the volume of headphones" },
	{ "brightness", &conf.brightness, 50, 10, 10, 100, "the screen's, %" },
	{ "game_rumble", &conf.game_rumble, .8, .1, 0, 1, "how strongly the game may shake it" },
	{ "swipe", &conf.swipe, 90, 10, 20, 400, "pixels that turn to the next cover" },
	{ "flick", &conf.flick, 5250, 250, 1000, 9000,
	  "pixels a second that carry a swipe on to a second game; faster goes further" },
	{ "loose", &conf.loose, 2, .5, 0, 8, "games that a hard flick coasts on past that" },
	{ "build_up", &conf.build_up, 1, .1, 0, 2,
	  "speed kept when swiping on before the covers stop; 0: none" },
	{ "wait_ms", &conf.wait_ms, 4, 1, 0, 14,
	  "wait this long into a frame before reading the lid" },
	{ "mode", &conf.mode, 0, 1, 0, 2, "0: the games; 1: juke, all that has music; 2: games and albums" },
	{ "shuffle", &conf.shuffle, 0, 1, 0, 2, "1: an album's songs; 2: everything" },
	{ "repeat", &conf.repeat, 0, 1, 0, 2, "1: the song; 2: everything played" },
	{ "crossfade", &conf.crossfade, 1, 1, 0, 1, "from music to a game; 0: one stops, the other starts" },
	{ "cross_ms", &conf.cross_ms, 700, 100, 50, 5000, "how long that takes the music" },
	{ "off_ms", &conf.off_ms, 2000, 250, 1000, 6000, "the power button held this long turns the console off" },
	{ "play_spin", &conf.play_spin, .55, .05, 0, 8, "turns a second while music plays" },
	{ "dim", &conf.dim, 30, 5, 5, 100,
	  "the screen's brightness, %, once the music player is left alone; as \"brightness\" or above: never" },
	{ "dim_s", &conf.dim_s, 30, 5, 5, 600, "seconds without a touch or a button until then" },
	{ "developer", &conf.developer, 0, 1, 0, 1, "1: the menu lists all of these" },
};
const int n_params = sizeof(params) / sizeof(params[0]);

void conf_defaults(void)
{
	for (int i = 0; i < n_params; i++)
		*params[i].v = params[i].def;
}

int conf_load(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[200], name[32];
	float v;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "%31[a-z_] %f", name, &v) == 2 && isfinite(v))
			for (int i = 0; i < n_params; i++)
				if (!strcmp(name, params[i].name))
					*params[i].v = fmaxf(params[i].min, fminf(params[i].max, v));
	fclose(f);
	return 0;
}

int conf_save(const char *path)
{
	char tmp[200];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	f = fopen(tmp, "w");
	if (!f)
		return -1;
	for (int i = 0; i < n_params; i++)
		fprintf(f, "%-11s %-8g # %g to %g, normally %g: %s\n", params[i].name, *params[i].v,
			params[i].min, params[i].max, params[i].def, params[i].help);
	if (fclose(f))
		return -1;
	return rename(tmp, path);
}

static float smooth(float x)
{
	x = fmaxf(0, fminf(1, x));
	return x * x * (3 - 2 * x);
}

static float since_ms(int64_t t, int64_t t0)
{
	return fmaxf(0, (t - t0) / 1e3f);
}

/* The lamp stays where it is in the room as the screen turns under it: at AT for
 * this state of the lid, and going there from where it was seen last. */
static float lamp(struct scene *s, const struct lid *l, int64_t t_now, float dt, float at)
{
	const int turning = l->state == LID_OPEN && t_now - l->t_rate < 100000;

	if (s->lit != l->state)
		s->astray += s->lamp - at;
	s->lit = l->state;
	s->lamp = at;
	/* nothing tells of a closing before its end, but the gyro of any turn */
	if (turning)
		s->astray -= l->rate * dt;
	s->astray = remainderf(s->astray, 180);	/* its two wedges are alike */
	s->astray *= expf(-dt / (turning && fabsf(l->rate) > 20 ? 1 : .15f));
	if (fabsf(s->astray) < .2f)
		s->astray = 0;
	return at + s->astray;
}

void scene_init(struct scene *s, const struct lid *l, int64_t t)
{
	memset(s, 0, sizeof(*s));
	s->ready = 1;
	s->prev = l->state;
	s->t_prev = t;
	s->t_open = t - 60000000;	/* found open: straight to the game */
	s->t_game = l->state == LID_OPEN && s->ready ? s->t_open : 0;
	s->open_from = 1;
	s->lit = l->state;
	s->lamp = l->state == LID_CLOSED ? 0 : -conf.lid.travel;
}

void scene_frame(struct scene *s, const struct lid *l, int64_t t_now, int64_t t,
		 struct frame *f)
{
	const float dt = fmaxf(1e-3f, fminf(.1f, (t - s->t_prev) / 1e6f));
	const float way = conf.gear < 0 ? -1 : 1;
	float p, ang, d = 0;

	s->t_prev = t;
	memset(f, 0, sizeof(*f));
	f->scale = 1;

	/* the player's disc gets going and stops by itself */
	s->idle += ((s->playing ? conf.play_spin * 360 : 0) - s->idle) * (1 - expf(-dt / .45f));
	if (l->state == LID_CLOSED && s->music == 2) {
		s->player = fminf(1, s->player + dt / .4f);
		s->turn = fmodf(s->turn + way * s->idle * dt, 360);
		f->turn = s->turn;
		f->turned = way * s->idle * dt;
		f->player = smooth(s->player);
		f->scale = 1 - (1 - JUKE_SCALE) * f->player;
		f->light = lamp(s, l, t_now, dt, 0);
		f->still = s->bare && s->player >= 1 && s->idle < 1 && !s->astray;
		s->bare = s->settled = 1;
		s->prev = LID_CLOSED;
		s->speed = s->idle;
		s->lid_prev = s->open_from = s->game = 0;
		s->engaged = 0;
		s->t_game = 0;
		return;
	}
	if (l->state == LID_CLOSED) {
		/* the cover comes back over whatever was there */
		float a = since_ms(t_now, l->t_state) / conf.close_ms;

		f->light = lamp(s, l, t_now, dt, 0);
		f->still = s->settled;
		s->settled = a >= 1 || s->prev == LID_CLOSED;
		f->cover = 2 * SIZE;
		f->cover_a = s->settled ? 1 : a;
		if (!s->settled) {
			f->turn = s->turn;
			f->game = s->game;
			return;	/* "prev" stays, so that this runs to its end */
		}
		s->prev = LID_CLOSED;
		s->bare = 0;
		s->player = 0;
		s->turn = s->speed = s->lid_prev = 0;
		s->engaged = 0;
		s->open_from = 0;
		s->t_game = 0;
		s->game = 0;
		return;
	}

	/* the lid at the time the picture is seen */
	ang = l->angle;
	if (l->state == LID_OPENING)
		ang += l->rate * conf.predict * (t - t_now) / 1e6f;
	ang = fmaxf(0, fminf(ang, 1.25f * conf.lid.travel));

	if (s->prev == LID_CLOSED) {	/* first frame of an opening */
		s->behind = l->release;
		s->lid_prev = 0;
		s->settled = 0;
	}
	if (s->behind > 0) {
		float left = conf.catch_ms < 1 ? 0 :
			s->behind * (1 - smooth(since_ms(t, l->t_state) / conf.catch_ms));

		if (l->state == LID_OPEN || left < .05f)
			s->behind = left = 0;
		ang = fmaxf(0, ang - left);
	}
	p = fminf(1, ang / conf.lid.travel);

	/* rigid at first; past coast_from the lid only pushes, like a thumb on
	 * a flywheel, so that the stop does not stop the disc */
	if (l->state == LID_OPENING || s->prev != LID_OPEN)
		d = conf.gear * (ang - s->lid_prev) * way;
	if (p >= conf.coast_from || l->state == LID_OPEN)
		s->engaged = 1;
	if (s->engaged) {
		float v;

		if (l->state == LID_OPEN) {
			/* the catch brakes it, then the motor takes it up */
			float ms, held;

			if (s->prev != LID_OPEN) {
				s->t_open = t;
				s->open_from = p;
				s->latched = s->speed;
			}
			ms = since_ms(t, s->t_open);
			held = s->latched * (1 - conf.latch_grip * smooth(ms / conf.latch_ms));
			v = held + (conf.spin * 360 - held) *
			    smooth((ms - conf.latch_ms) / conf.spinup_ms);
		} else {
			v = s->speed * expf(-dt * 1000 / conf.coast_ms);
		}
		if (s->music && l->state == LID_OPEN) {
			/* it has been read: down to where it can be looked at */
			float k = smooth((since_ms(t, s->t_open) - conf.latch_ms - conf.spinup_ms) / 1200);

			v += (s->idle - v) * (s->bare ? 1 : k);
			s->player = s->bare ? 1 : k;
		}
		if (l->state == LID_OPEN || d < v * dt)
			d = v * dt;
	}
	s->lid_prev = ang;
	s->speed = d / dt;
	s->turn = fmodf(s->turn + way * d, 360);

	if (l->state == LID_OPEN) {
		float trail;

		/* ease over what the angle fell short by */
		p = s->open_from + (1 - s->open_from) * smooth(since_ms(t, s->t_open) / 150);
		if (!s->t_game && s->ready && since_ms(t, s->t_open) >= conf.hold_ms)
			s->t_game = t;
		f->game = s->game = s->t_game ?
			smooth((since_ms(t, s->t_game) + 1) / conf.fade_ms) : 0;
		/* down to a hum as the game comes, which trails off under it */
		trail = s->t_game ? fmaxf(0, 1 - since_ms(t, s->t_game) / conf.trail_ms) : 1;
		f->rumble = conf.rumble * trail * (1 - .65f * f->game) *
			    smooth((since_ms(t, s->t_open) - conf.latch_ms) / conf.spinup_ms);
		if (s->music)	/* the motor is not felt once it runs evenly */
			f->rumble *= 1 - s->player;
		if (p >= 1)
			s->open_from = 1;
		f->still = s->settled;
		s->settled = f->game >= 1 && trail <= 0;
	}
	s->prev = l->state;

	f->turn = s->turn;
	f->turned = way * d;
	f->light = lamp(s, l, t_now, dt, -p * conf.lid.travel);
	f->scale = 1 - conf.grow * (1 - smooth(p));
	if (s->bare) {
		f->scale = 1;
	} else if (l->state == LID_OPEN) {
		/* down onto the spindle with the catch, and slower back up */
		float ms = since_ms(t, s->t_open) - conf.latch_ms;

		f->scale -= conf.seat * (ms < 0 ? smooth(1 + ms / conf.latch_ms) :
					 1 - smooth(ms / (2 * conf.latch_ms)));
	}
	/* the cover shrinks to the middle; 509 px is the corner, plus the edge */
	f->cover = (510 + conf.soft) * (1 - p / conf.reveal_end);
	if (s->bare)
		f->cover = 0;
	f->cover_a = f->cover > 0;
	if (s->music) {
		f->player = s->player;
		f->scale *= 1 - (1 - JUKE_SCALE) * s->player;
	}
}
