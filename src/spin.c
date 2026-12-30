// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Milestone M3: a cover, a disc and the lid. No emulator, no library.
 *
 *   spin [-v] [-n]  -v tells of every opening, -n leaves the gyro alone
 *
 * With the lid open, Select shows the settings: up and down choose, left and
 * right change, Start puts the chosen one back to normal. They are kept in
 * /games/spin.conf, which is also read again whenever it changes.
 *
 * Draws with the CPU straight to the display, so it needs no GPU driver.
 */
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "imu.h"
#include "rumble.h"
#include "scene.h"

#define CONF	"/games/spin.conf"
#define WORKERS	8		/* threads that draw, with the main one */
#define SLICES	24		/* pieces of a picture they share out */

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static void __attribute__((noreturn)) die(const char *what)
{
	fprintf(stderr, "spin: %s: %s\n", what, strerror(errno));
	exit(1);
}

/* --- drawing in parallel --- */

static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_new = PTHREAD_COND_INITIALIZER, job_done = PTHREAD_COND_INITIALIZER;
static void (*job)(int, int);
static int job_next = SLICES, job_left;

/* with the lock held */
static void work(void)
{
	while (job_next < SLICES) {
		int i = job_next++;
		void (*fn)(int, int) = job;

		pthread_mutex_unlock(&job_lock);
		fn(i * SIZE / SLICES, (i + 1) * SIZE / SLICES);
		pthread_mutex_lock(&job_lock);
		if (!--job_left)
			pthread_cond_signal(&job_done);
	}
}

static void *worker(void *arg)
{
	(void)arg;
	pthread_mutex_lock(&job_lock);
	for (;;) {
		work();
		pthread_cond_wait(&job_new, &job_lock);
	}
	return NULL;
}

static void run(void (*fn)(int, int))
{
	pthread_mutex_lock(&job_lock);
	job = fn;
	job_next = 0;
	job_left = SLICES;
	pthread_cond_broadcast(&job_new);
	work();
	while (job_left)
		pthread_cond_wait(&job_done, &job_lock);
	pthread_mutex_unlock(&job_lock);
}

/* --- the display --- */

static struct buf { uint32_t fb, *px; int stride; } bufs[2];
static int card;
static uint32_t crtc;
static int64_t period = 16593;

static void display_open(void)
{
	uint32_t crtcs[8], conns[8], encs[8];
	struct drm_mode_modeinfo modes[32];
	struct drm_mode_card_res res = {
		.crtc_id_ptr = (uintptr_t)crtcs, .count_crtcs = 8,
		.connector_id_ptr = (uintptr_t)conns, .count_connectors = 8 };
	struct drm_mode_get_connector con = {
		.modes_ptr = (uintptr_t)modes, .count_modes = 32,
		.encoders_ptr = (uintptr_t)encs, .count_encoders = 8 };
	struct drm_mode_crtc set = { .count_connectors = 1, .mode_valid = 1 };

	card = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (card < 0)
		die("/dev/dri/card0");
	if (ioctl(card, DRM_IOCTL_MODE_GETRESOURCES, &res) || !res.count_crtcs ||
	    !res.count_connectors)
		die("no display");
	con.connector_id = conns[0];
	if (ioctl(card, DRM_IOCTL_MODE_GETCONNECTOR, &con) || !con.count_modes ||
	    modes[0].hdisplay != SIZE || modes[0].vdisplay != SIZE)
		die("no 720x720 mode");
	period = 1000LL * modes[0].htotal * modes[0].vtotal / modes[0].clock;

	for (int i = 0; i < 2; i++) {
		struct drm_mode_create_dumb d = { .width = SIZE, .height = SIZE, .bpp = 32 };
		struct drm_mode_map_dumb m = { 0 };
		struct drm_mode_fb_cmd2 fb = { .width = SIZE, .height = SIZE,
			.pixel_format = DRM_FORMAT_XRGB8888 };

		if (ioctl(card, DRM_IOCTL_MODE_CREATE_DUMB, &d))
			die("a picture's memory");
		m.handle = fb.handles[0] = d.handle;
		fb.pitches[0] = d.pitch;
		if (ioctl(card, DRM_IOCTL_MODE_ADDFB2, &fb) ||
		    ioctl(card, DRM_IOCTL_MODE_MAP_DUMB, &m))
			die("a picture");
		bufs[i].fb = fb.fb_id;
		bufs[i].stride = d.pitch / 4;
		bufs[i].px = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, card, m.offset);
		if (bufs[i].px == MAP_FAILED)
			die("mapping a picture");
	}
	set.crtc_id = crtc = crtcs[0];
	set.set_connectors_ptr = (uintptr_t)conns;
	set.fb_id = bufs[0].fb;
	set.mode = modes[0];
	if (ioctl(card, DRM_IOCTL_MODE_SETCRTC, &set))
		die("the display is in use");
}

/* Show it at the next refresh, wait for that, and return when it was. */
static int64_t show(struct buf *b)
{
	struct drm_mode_crtc_page_flip flip = { .crtc_id = crtc, .fb_id = b->fb,
		.flags = DRM_MODE_PAGE_FLIP_EVENT };
	union { struct drm_event e; struct drm_event_vblank v; char c[256]; } ev;
	struct pollfd p = { card, POLLIN, 0 };

	if (ioctl(card, DRM_IOCTL_MODE_PAGE_FLIP, &flip))
		die("showing a picture");
	while (poll(&p, 1, 1000) < 0)
		if (errno != EINTR)
			die("the display");
	if (!p.revents || read(card, &ev, sizeof(ev)) < (ssize_t)sizeof(ev.v))
		die("the display stopped");
	return ev.v.tv_sec * 1000000LL + ev.v.tv_usec;
}

/* --- the lid --- */

static struct lid lid;
static pthread_mutex_t lid_lock = PTHREAD_MUTEX_INITIALIZER;

static void *watch_imu(void *arg)
{
	int bad = 0;

	(void)arg;
	while (!stop && bad < 20) {
		int16_t z;
		int64_t t;
		int tries;

		if (imu_sample(GYRO_Z, 1, &z, &t, &tries)) {
			bad++;
			continue;
		}
		bad = 0;
		if (tries < 4) {
			pthread_mutex_lock(&lid_lock);
			lid_gyro(&lid, t, z / GYRO_LSB);
			pthread_mutex_unlock(&lid_lock);
		}
	}
	if (bad)
		fprintf(stderr, "spin: the gyro stopped; openings are made up from here\n");
	return NULL;
}

/* --- settings --- */

static int panel, chosen;
static struct timespec conf_time;

static void conf_check(void)
{
	struct stat st;

	if (stat(CONF, &st) || (st.st_mtim.tv_sec == conf_time.tv_sec &&
				st.st_mtim.tv_nsec == conf_time.tv_nsec))
		return;
	conf_time = st.st_mtim;
	pthread_mutex_lock(&lid_lock);
	conf_load(CONF);
	pthread_mutex_unlock(&lid_lock);
}

static void press(int code)
{
	const struct param *p = &params[chosen];
	float v = *p->v;

	if (code == BTN_SELECT) {
		panel = !panel;
		return;
	}
	if (!panel)
		return;
	if (code == BTN_DPAD_UP)
		chosen = (chosen + n_params - 1) % n_params;
	else if (code == BTN_DPAD_DOWN)
		chosen = (chosen + 1) % n_params;
	else if (code == BTN_DPAD_LEFT)
		v -= p->step;
	else if (code == BTN_DPAD_RIGHT)
		v += p->step;
	else if (code == BTN_START)
		v = p->def;
	v = fmaxf(p->min, fminf(p->max, roundf(v * 1000) / 1000));
	if (v == *p->v)
		return;
	pthread_mutex_lock(&lid_lock);
	*p->v = v;
	pthread_mutex_unlock(&lid_lock);
	conf_save(CONF);
	conf_check();
}

#define PITCH	((SIZE - 30) / n_params)

static void draw_panel(struct buf *b)
{
	char s[40];

	for (int y = 8; y < 28 + n_params * PITCH; y++)
		for (int x = 48; x < 408; x++)
			b->px[(size_t)y * b->stride + x] = 0x10121a;
	for (int i = 0; i < n_params; i++) {
		uint32_t c = i == chosen ? 0xffd060 : 0xc0c0c8;

		snprintf(s, sizeof(s), "%c%-11s%7g%s", i == chosen ? '>' : ' ', params[i].name,
			 *params[i].v, *params[i].v == params[i].def ? "" : " :");
		draw_text(b->px, b->stride, 60, 20 + i * PITCH, 4, c, s);
	}
}

/* --- */

static int find_pad(void)
{
	for (int i = 0; i < 16; i++) {
		char path[32], name[64] = "";
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		if (!strcmp(name, "gpio-keys-gamepad"))
			return fd;
		close(fd);
	}
	return -1;
}

static struct frame frame;
static struct buf *target;
static void draw_job(int y0, int y1)
{
	draw_rows(&frame, target->px, target->stride, y0, y1);
}

int main(int argc, char **argv)
{
	int verbose = 0, no_gyro = 0;
	struct sigaction sa = { .sa_handler = on_signal };
	struct pollfd in[2] = { { .events = POLLIN }, { .events = POLLIN } };
	int closed, back = 1, gyro, redraw = 1, frames = 0, late = 0;
	int64_t flipped = 0, checked = 0, cost = 0, worst = 0, began = 0, start = now_us();
	enum lid_state was;
	unsigned int read_at = 0;
	pthread_t th;
	struct scene scene;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) {
			verbose = 1;
		} else if (!strcmp(argv[i], "-n")) {
			no_gyro = 1;
		} else {
			fprintf(stderr, "usage: spin [-v] [-n]\n");
			return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	conf_defaults();
	conf_check();
	if (!conf_time.tv_sec)
		conf_save(CONF);
	in[0].fd = hall_open(&closed);
	if (in[0].fd < 0)
		return 1;
	in[1].fd = find_pad();
	lid_init(&lid, &conf.lid, closed, now_us());
	scene_init(&scene, &lid, now_us());
	was = lid.state;

	for (int i = 1; i < WORKERS; i++)
		pthread_create(&th, NULL, worker, NULL);
	draw_init(run);
	display_open();
	rumble_start();
	gyro = !no_gyro && !imu_start() && !pthread_create(&th, NULL, watch_imu, NULL);

	if (verbose)
		printf("ready after %.1f s, gyro %s\n", (now_us() - start) / 1e6, gyro ? "on" : "missing");

	while (!stop) {
		struct input_event ev;
		struct lid l;
		int64_t t, seen;

		/* a touch into the frame, so the lid is read as late as may be */
		t = now_us();
		if (flipped && t < flipped + conf.wait_ms * 1000)
			usleep(flipped + conf.wait_ms * 1000 - t);

		while (read(in[0].fd, &ev, sizeof(ev)) == sizeof(ev))
			if (ev.type == EV_SW && ev.code == SW_LID) {
				pthread_mutex_lock(&lid_lock);
				lid_hall(&lid, ev.input_event_sec * 1000000LL + ev.input_event_usec,
					 ev.value);
				pthread_mutex_unlock(&lid_lock);
				redraw = 1;
				if (ev.value)
					panel = 0;
			}
		while (in[1].fd >= 0 && read(in[1].fd, &ev, sizeof(ev)) == sizeof(ev))
			if (ev.type == EV_KEY && ev.value) {
				/* the shoulders are in reach with the lid closed */
				if (ev.code != BTN_TL && ev.code != BTN_TR && ev.code != BTN_TL2 &&
				    ev.code != BTN_TR2 && ev.code != BTN_THUMBR) {
					pthread_mutex_lock(&lid_lock);
					lid_button(&lid, now_us());
					pthread_mutex_unlock(&lid_lock);
				}
				if (lid.state != LID_CLOSED)
					press(ev.code);
				redraw = 1;
			}
		t = now_us();
		if (t - checked > 500000) {
			struct timespec old = conf_time;

			conf_check();
			redraw |= old.tv_sec != conf_time.tv_sec || old.tv_nsec != conf_time.tv_nsec;
			checked = t;
		}

		pthread_mutex_lock(&lid_lock);
		lid_tick(&lid, t);
		l = lid;
		pthread_mutex_unlock(&lid_lock);

		/* on the screen from the next refresh, its middle half of one later */
		seen = flipped + period + period / 2;
		if (seen < t)
			seen = t + period;
		scene_frame(&scene, &l, t, seen, &frame);
		rumble_set(frame.rumble);

		if (verbose && l.state == LID_OPEN && was == LID_OPENING)
			printf("open: %.1f deg, %.1f before the hall, %.0f ms after it%s, top %.0f deg/s; "
			       "%d frames, %d late, %u gyro readings, drawing %.1f ms, worst %.1f\n",
			       l.angle, l.release, (l.t_state - began) / 1e3,
			       l.canned ? " (made up)" : "", l.peak, frames, late, l.n - read_at,
			       frames ? cost / 1e3 / frames : 0, worst / 1e3);
		if (verbose && l.state == LID_CLOSED && was != LID_CLOSED)
			printf("closed%s: %d frames, %d late, drawing %.1f ms, worst %.1f\n",
			       was == LID_OPENING ? " before it was open" : "",
			       frames, late, frames ? cost / 1e3 / frames : 0, worst / 1e3);
		if (l.state != LID_CLOSED && l.state != was) {
			began = l.t_state;
			read_at = l.n;
			frames = late = 0;
			cost = worst = 0;
		}
		was = l.state;

		if (frame.still && !redraw) {
			/* a still picture: sleep until something happens */
			flipped = 0;
			poll(in, 2, 200);
			continue;
		}
		redraw = 0;
		target = &bufs[back];
		draw_ready();
		run(draw_job);
		if (panel)
			draw_panel(target);
		seen = now_us() - t;
		cost += seen;
		if (seen > worst)
			worst = seen;
		t = show(target);
		if (flipped && t - flipped > period * 3 / 2)
			late++;
		frames++;
		flipped = t;
		back = !back;
	}
	if (gyro) {
		pthread_join(th, NULL);
		imu_stop();
	}
	return 0;
}
