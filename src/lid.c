// SPDX-License-Identifier: GPL-2.0-or-later
#include <math.h>
#include <string.h>

#include "lid.h"

#define SILENT_US	100000	/* no sample for this long: no gyro */
#define AT(l, i)	((l)->ring[(i) % LID_RING])

static void enter(struct lid *l, enum lid_state s, int64_t t)
{
	l->state = s;
	l->t_state = t;
}

void lid_init(struct lid *l, const struct lid_conf *c, int closed, int64_t t)
{
	memset(l, 0, sizeof(*l));
	l->c = c;
	enter(l, closed ? LID_CLOSED : LID_OPEN, t);
	l->angle = closed ? 0 : c->travel;
}

/* One step of the opening, from the sample before to this one. */
static void step(struct lid *l, int64_t t0, float z0, int64_t t, float z)
{
	const struct lid_conf *c = l->c;

	z0 -= l->bias;
	z -= l->bias;
	l->angle = fmaxf(0, l->angle + (z0 + z) / 2 * (t - t0) / 1e6f);
	l->rate = z;
	l->peak = fmaxf(l->peak, z);
	if (t > l->t_state && l->angle > c->open_at * c->travel &&
	    z < fmaxf(20, c->quiet * l->peak)) {
		if (!l->t_quiet)
			l->t_quiet = t;
		if (t - l->t_quiet >= c->quiet_ms * 1000)
			enter(l, LID_OPEN, t);
	} else {
		l->t_quiet = 0;
	}
}

void lid_gyro(struct lid *l, int64_t t, float z)
{
	int had = l->n > 0;
	int64_t t0 = had ? AT(l, l->n - 1).t : t;
	float z0 = had ? AT(l, l->n - 1).z : z;

	AT(l, l->n).t = t;
	AT(l, l->n).z = z;
	l->n++;
	if (l->state == LID_CLOSED && fabsf(z) < 30) {
		/* the gyro's own error, over about a second */
		float k = fminf(1, (t - t0) / 1e6f);

		l->bias = fmaxf(-5, fminf(5, l->bias + (z - l->bias) * k));
	}
	if (l->state == LID_OPENING && !l->canned)
		step(l, t0, z0, t, z);
	else
		l->rate = z - l->bias;
	l->t_rate = t;
}

void lid_hall(struct lid *l, int64_t t, int closed)
{
	unsigned int i, oldest = l->n > LID_RING ? l->n - LID_RING : 0;

	if (closed) {
		if (l->state != LID_CLOSED)
			enter(l, LID_CLOSED, t);
		l->angle = l->peak = l->release = 0;
		l->canned = 0;
		l->t_quiet = 0;
		return;
	}
	if (l->state != LID_CLOSED)
		return;
	enter(l, LID_OPENING, t);

	/* The magnet let go some degrees in: find where the motion began, and
	 * add it up from there. Samples newer than the report are in it too. */
	for (i = l->n; i > oldest && AT(l, i - 1).t > t; i--)
		;
	while (i > oldest && AT(l, i - 1).t > t - l->c->back_ms * 1000 &&
	       AT(l, i - 1).z - l->bias > l->c->moving)
		i--;
	for (i++; i < l->n; i++) {
		step(l, AT(l, i - 1).t, AT(l, i - 1).z, AT(l, i).t, AT(l, i).z);
		if (AT(l, i).t <= t)
			l->release = l->angle;
	}
}

void lid_blind(struct lid *l, int64_t t)
{
	if (l->state != LID_OPENING)
		return;
	l->canned = 1;
	l->t_rate = t;
}

void lid_button(struct lid *l, int64_t t)
{
	if (l->state == LID_OPENING)
		enter(l, LID_OPEN, t);
}

void lid_tick(struct lid *l, int64_t t)
{
	if (l->state != LID_OPENING)
		return;
	if (!l->canned && t - l->t_rate > SILENT_US && t - l->t_state > 20000) {
		l->canned = 1;
		l->t_rate = t;
	}
	if (l->canned) {
		l->rate = l->c->travel / l->c->canned_ms * 1000;
		l->angle += l->rate * (t - l->t_rate) / 1e6f;
		l->t_rate = t;
		if (l->angle >= l->c->travel) {
			l->angle = l->c->travel;
			l->rate = 0;
			enter(l, LID_OPEN, t);
		}
	}
}
