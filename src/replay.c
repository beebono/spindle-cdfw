// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * On the computer: put fliplog's logs through the lid tracker and the
 * animation, as the console would run them.
 *
 *   replay [-c CONF] LOG.csv...         a line for every opening
 *   replay [-c CONF] -p N DIR LOG.csv   and opening N's frames to DIR
 *
 * Fails if an opening is not taken as open, or if the disc turns back by over
 * a degree in one frame of it.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "imu.h"
#include "scene.h"

#define FRAME_US 16593		/* the panel's 60.27 Hz */
#define DELAY_US 21000		/* from reading the lid to mid-screen */

static void run(void (*job)(int, int)) { job(0, SIZE); }

static void ppm(const struct frame *f, const char *dir, int n)
{
	static uint32_t px[SIZE * SIZE];
	char path[300];
	FILE *o;

	draw_ready();
	draw_rows(f, px, SIZE, 0, SIZE);
	snprintf(path, sizeof(path), "%s/%03d.ppm", dir, n);
	o = fopen(path, "wb");
	if (!o)
		exit(1);
	fprintf(o, "P6 %d %d 255\n", SIZE, SIZE);
	for (int i = 0; i < SIZE * SIZE; i++) {
		fputc(px[i] >> 16, o);
		fputc(px[i] >> 8, o);
		fputc(px[i], o);
	}
	fclose(o);
}

int main(int argc, char **argv)
{
	const char *dir = NULL;
	int pick = 0, bad = 0, all = 0;

	conf_defaults();
	for (argv++, argc--; argc > 1 && argv[0][0] == '-';) {
		if (!strcmp(argv[0], "-c") && !conf_load(argv[1])) {
			argv += 2, argc -= 2;
		} else if (!strcmp(argv[0], "-p") && argc > 3) {
			pick = atoi(argv[1]);
			dir = argv[2];
			argv += 3, argc -= 3;
			draw_init(run, &(const struct art){ "REPLAY", 0, 1, 1 }, 1);
		} else {
			return 2;
		}
	}
	for (; argc > 0; argv++, argc--) {
		FILE *in = fopen(*argv, "r");
		int openings = 0, shot = 0, ready = 0, closed;
		int64_t next = 0, from = 0;
		float back = 0;
		char line[200];
		struct lid lid;
		struct scene sc;
		struct frame f;

		if (!in) {
			perror(*argv);
			return 2;
		}
		printf("%s\n       at s  release  at open  ms to open\n", *argv);
		while (fgets(line, sizeof(line), in)) {
			int v[7], gyro;
			long long t;

			gyro = sscanf(line, "%lld,%d,%d,%d,%d,%d,%d,%d", &t, v, v + 1, v + 2,
				      v + 3, v + 4, v + 5, v + 6) == 8;
			if (!gyro && sscanf(line, "%lld,hall,%d", &t, &closed) != 2)
				continue;
			if (!ready) {
				lid_init(&lid, &conf.lid, closed, t);
				scene_init(&sc, &lid, t);
				next = t;
				ready = 1;
				continue;
			}
			for (; next < t; next += FRAME_US) {
				enum lid_state was = sc.prev;

				lid_tick(&lid, next);
				scene_frame(&sc, &lid, next, next + DELAY_US, &f);
				if (dir && openings == pick && shot < 200 && !f.still)
					ppm(&f, dir, shot++);
				if (lid.state == LID_CLOSED)
					continue;
				back = fminf(back, f.turned * (conf.gear < 0 ? -1 : 1));
				if (lid.state == LID_OPEN && was != LID_OPEN) {
					printf("  %9.2f  %7.1f  %7.1f  %10.0f\n", from / 1e6,
					       lid.release, lid.angle, (lid.t_state - from) / 1e3);
					if (back < -1) {
						printf("  the disc went back %.1f deg\n", -back);
						bad++;
					}
				}
			}
			if (gyro) {
				lid_gyro(&lid, t, v[2] / GYRO_LSB);
				continue;
			}
			if (closed && lid.state == LID_OPENING) {
				printf("  %9.2f  never taken as open\n", from / 1e6);
				bad++;
			} else if (!closed && lid.state == LID_CLOSED) {
				openings++;
				all++;
				back = 0;
				from = t;
			}
			lid_hall(&lid, t, closed);
		}
		fclose(in);
	}
	printf("%d openings, %d problems\n", all, bad);
	return bad > 0;
}
