// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Milestone M1: log the lid's motion and the hall switch on one clock.
 *
 *   fliplog NAME [SECONDS]     to /games/flips/NAME-N.csv, until Ctrl-C
 *
 * Lines: t_us,gx,gy,gz,ax,ay,az,retries  raw counts (see imu.h), or
 * t_us,hall,1|0 (1 closed). t_us is CLOCK_MONOTONIC.
 */
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "imu.h"

#define DIR_OUT		"/games/flips"

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

int main(int argc, char **argv)
{
	int hall, closed, opens = 0, lost = 0, in_row = 0;
	int64_t t = 0, start, end = INT64_MAX, last = 0, gap = 0, shown = 0;
	struct sigaction sa = { .sa_handler = on_signal };
	char path[200];
	long n = 0, retried = 0;
	FILE *out;

	if (argc < 2 || argc > 3 || strchr(argv[1], '/')) {
		fprintf(stderr, "usage: fliplog NAME [SECONDS]\n");
		return 2;
	}
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	hall = hall_open(&closed);
	if (hall < 0 || imu_start())
		return 1;

	mkdir(DIR_OUT, 0755);
	for (int i = 1; ; i++) {
		snprintf(path, sizeof(path), DIR_OUT "/%s-%d.csv", argv[1], i);
		if (access(path, F_OK))
			break;
	}
	out = fopen(path, "w");
	if (!out) {
		perror(path);
		imu_stop();
		return 1;
	}
	fprintf(out, "# fliplog 1, gyro 16.4 counts per deg/s, accel 4096 per g\n%lld,hall,%d\n",
		(long long)now_us(), closed);
	printf("logging to %s, lid %s. Ctrl-C ends it.\n", path, closed ? "closed" : "open");
	fflush(stdout);

	start = now_us();
	if (argc == 3)
		end = start + atoi(argv[2]) * 1000000LL;
	while (!stop && now_us() < end) {
		struct input_event ev;
		int16_t v[6];
		int retries;

		while (read(hall, &ev, sizeof(ev)) == sizeof(ev))
			if (ev.type == EV_SW && ev.code == SW_LID) {
				fprintf(out, "%lld,hall,%d\n", (long long)ev.input_event_sec * 1000000LL +
					ev.input_event_usec, ev.value);
				opens += !ev.value;
				printf("\r%s  opened %d times ", ev.value ? "closed" : "open  ", opens);
				fflush(stdout);
			}
		if (imu_sample(GYRO_X, 6, v, &t, &retries)) {
			lost++;
			if (++in_row == 10) {
				fprintf(stderr, "\nfliplog: the CM4 stopped answering\n");
				break;
			}
			continue;
		}
		in_row = 0;
		fprintf(out, "%lld,%d,%d,%d,%d,%d,%d,%d\n", (long long)t,
			v[0], v[1], v[2], v[3], v[4], v[5], retries);
		if (last && t - last > gap)
			gap = t - last;
		last = t;
		n++;
		retried += retries > 0;
		if (t - shown > 2000000) {
			fflush(out);
			shown = t;
		}
	}
	t = now_us() - start;
	imu_stop();
	fflush(out);
	fsync(fileno(out));
	fclose(out);
	printf("\n%s: %ld samples, %.0f per second, longest gap %.1f ms, %ld re-read, %d lost, opened %d times\n",
	       path, n, n * 1e6 / t, gap / 1e3, retried, lost, opens);
	return in_row == 10;
}
