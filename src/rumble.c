// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The vibration motor, with a strength. Its driver only has on and off, and
 * the supply's lowest voltage already runs it at two thirds of its full shake.
 * So it is pulsed faster than it can follow. Measured with the lid's
 * accelerometer, at 10 ms a pulse:
 *
 *   share on   8%   15%   25%   40%   65%   100%
 *   shake, mg   4    18    50    86    92     79
 *
 * Past 40% it no longer shakes harder, but turns faster. Those are with the
 * motor settled. It takes about a tenth of a second to follow, which is long
 * next to a fade, so it is pushed ahead of where it is thought to be.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "imu.h"
#include "rumble.h"

#define PULSE_US 10000
#define LAG	(PULSE_US / 80000.f)	/* how much of the way it gets in a pulse */
#define PUSH	2.5f

static int motor = -1, effect;
static float strength;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static void run(int on)
{
	struct input_event ev = { .type = EV_FF, .code = effect, .value = on };

	if (write(motor, &ev, sizeof(ev)) != sizeof(ev))
		perror("rumble");
}

static void until(int64_t us)
{
	struct timespec t = { us / 1000000, us % 1000000 * 1000 };

	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
		;
}

static void *pulse(void *arg)
{
	float at = 0;		/* where the motor should have got to */
	int64_t t = 0;
	int on = 0;

	(void)arg;
	for (;;) {
		float s, share;

		pthread_mutex_lock(&lock);
		while (strength <= .02f) {
			if (on)
				run(on = 0);
			t = 0;
			at = 0;
			pthread_cond_wait(&changed, &lock);
		}
		s = strength;
		pthread_mutex_unlock(&lock);

		/* 10% is where it starts to turn */
		share = .1f + .5f * s;
		share += (share - at) * PUSH;
		share = share < 0 ? 0 : share > 1 ? 1 : share;
		at += (share - at) * LAG;
		if (!t)
			t = now_us();
		if (!on && share > .02f)
			run(on = 1);
		if (on && share < .95f) {
			until(t + (int64_t)(share * PULSE_US));
			run(on = 0);
		}
		t += PULSE_US;
		if (t < now_us())	/* held up: don't rush to catch up */
			t = now_us();
		until(t);
	}
	return NULL;
}

int rumble_start(void)
{
	struct ff_effect e = { .type = FF_RUMBLE, .id = -1,
			       .u.rumble.strong_magnitude = 0xffff };
	struct sched_param rt = { .sched_priority = 10 };
	pthread_t th;

	for (int i = 0; i < 16 && motor < 0; i++) {
		char path[32], name[64] = "";
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		if (!strcmp(name, "sc27xx:vibrator"))
			motor = fd;
		else
			close(fd);
	}
	if (motor < 0 || ioctl(motor, EVIOCSFF, &e) < 0 ||
	    pthread_create(&th, NULL, pulse, NULL)) {
		fprintf(stderr, "rumble: no motor\n");
		return -1;
	}
	effect = e.id;
	pthread_setschedparam(th, SCHED_FIFO, &rt);
	return 0;
}

void rumble_set(float s)
{
	pthread_mutex_lock(&lock);
	if (s != strength) {
		strength = s;
		pthread_cond_signal(&changed);
	}
	pthread_mutex_unlock(&lock);
}
