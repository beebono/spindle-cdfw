/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LID_H
#define LID_H
#include <stdint.h>

/*
 * The lid tracker. The hall switch gives the zero, the gyro the angle from
 * there, for one opening at a time. It only takes timestamped samples, so
 * recorded logs replay through it (replay.c).
 */
struct lid_conf {
	float travel;		/* deg, closed to open */
	float open_at;		/* share of the travel past which a stop is "open" */
	float moving;		/* deg/s: looking back, the lid already turned */
	float back_ms;		/* how far before the hall's release to look */
	float quiet;		/* share of the peak rate that counts as stopped */
	float quiet_ms;		/* for this long */
	float canned_ms;	/* the opening's length when the gyro is silent */
};

enum lid_state { LID_CLOSED, LID_OPENING, LID_OPEN };

#define LID_RING 512
struct lid {
	const struct lid_conf *c;
	enum lid_state state;
	float angle, rate, peak;	/* deg, deg/s; + opens */
	float release;			/* deg already turned at the hall's report */
	int canned;			/* the gyro was silent: angle is made up */
	int64_t t_state;		/* when the state began */
	int64_t t_rate, t_quiet;
	float bias;
	struct { int64_t t; float z; } ring[LID_RING];
	unsigned int n;
};

void lid_init(struct lid *l, const struct lid_conf *c, int closed, int64_t t);
void lid_gyro(struct lid *l, int64_t t, float z);
void lid_hall(struct lid *l, int64_t t, int closed);
void lid_blind(struct lid *l, int64_t t);	/* the gyro slept through it: make it up */
void lid_button(struct lid *l, int64_t t);	/* one that the closed lid covers */
void lid_tick(struct lid *l, int64_t t);	/* before reading it, each frame */
#endif
