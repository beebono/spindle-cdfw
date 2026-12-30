// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The console's one program: covers to swipe through, a disc that follows the
 * lid, and the game behind it.
 *
 *   spindle [-v] [-n]   -v tells of every opening, -n leaves the gyro alone
 *
 * With the lid open, the side button shows the settings: up and down choose,
 * left and right change, Start puts the chosen one back to normal. They are
 * kept in /games/spindle.conf, which is also read again whenever it changes.
 *
 * Draws with the CPU straight to the display, so it needs no GPU driver.
 */
#define _GNU_SOURCE
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "audio.h"
#include "core.h"
#include "imu.h"
#include "libretro.h"
#include "rumble.h"
#include "scene.h"

#define CONF	"/games/spindle.conf"
#define CONF_M3	"/games/spin.conf"	/* the prototype's */
#define SAVES	"/games/saves"
#define CORE	"/usr/lib/libretro/arq_psx_libretro.so"
#define WORKERS	6		/* threads that draw, with the main one: on the small
				 * cores, as the big ones run the game */

/* M4: two games, by hand. A library comes with M5. */
static const struct game games[] = {
	{ "Rayman", 1, { "/games/Rayman.chd" } },
	{ "Vigilante 8", 1, { "/games/Vigilante 8.chd" } },
	/* with the first game as another disc, it opens that one's levels */
	{ "Vigilante 8 - 2nd Offense", 2, { "/games/Vigilante 8 - 2nd Offense.chd",
					    "/games/Vigilante 8.chd" } },
};
static const struct art art[] = {
	{ "RAYMAN", 1, 1, 1 },
	{ "VIGILANTE 8", 0, 1, 1 },
	{ "VIGILANTE 8|2ND OFFENSE", 2, 1, 2 },
	{ "OLD LEVELS|FOR 2ND OFFENSE", 3, 2, 2 },
};
#define GAMES (int)(sizeof(games) / sizeof(games[0]))
#define ARTS (int)(sizeof(art) / sizeof(art[0]))
#define SLICES	24		/* pieces of a picture they share out */

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static void __attribute__((noreturn)) die(const char *what)
{
	fprintf(stderr, "spindle: %s: %s\n", what, strerror(errno));
	exit(1);
}

/* --- the processor's speed --- */

/* The kernel takes a few frames to notice work, and an opening is over in ten:
 * ask for full speed while one lasts. */
static void hurry(int on)
{
	static const char *const cluster[] = { "0", "6" };
	static char least[2][16], most[2][16];
	static int now;

	if (on == now)
		return;
	now = on;
	for (int i = 0; i < 2; i++) {
		char path[80];
		FILE *f;

		if (!least[i][0]) {
			for (int k = 0; k < 2; k++) {
				snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/policy%s/cpuinfo_%s_freq",
					 cluster[i], k ? "max" : "min");
				f = fopen(path, "r");
				if (!f || !fgets(k ? most[i] : least[i], 16, f))
					now = 0;
				if (f)
					fclose(f);
			}
		}
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpufreq/policy%s/scaling_min_freq",
			 cluster[i]);
		f = fopen(path, "w");
		if (f) {
			fputs(on ? most[i] : least[i], f);
			fclose(f);
		}
	}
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
		if (lid.state == LID_OPEN)	/* nothing to follow until it shuts */
			usleep(10000);
		if (tries < 4) {
			pthread_mutex_lock(&lid_lock);
			lid_gyro(&lid, t, z / GYRO_LSB);
			pthread_mutex_unlock(&lid_lock);
		}
	}
	if (bad)
		fprintf(stderr, "spindle: the gyro stopped; openings are made up from here\n");
	return NULL;
}

/* --- settings --- */

static int panel, chosen;	/* the row after the settings restarts the game */
static int64_t unsaved;		/* since when, or 0 */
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

static void change(const struct param *p, float v)
{
	v = fmaxf(p->min, fminf(p->max, roundf(v * 1000) / 1000));
	if (v == *p->v)
		return;
	pthread_mutex_lock(&lid_lock);
	*p->v = v;
	pthread_mutex_unlock(&lid_lock);
	unsaved = now_us();
}

/* A little after the last change: writing it can take longer than a frame. */
static void conf_keep(int now)
{
	struct stat st;

	if (!unsaved || (!now && now_us() - unsaved < 2000000))
		return;
	unsaved = 0;
	if (!conf_save(CONF) && !stat(CONF, &st))
		conf_time = st.st_mtim;
}

static void press(int code)
{
	const struct param *p = &params[chosen < n_params ? chosen : 0];
	float v = *p->v;

	if (code == BTN_THUMBR) {
		panel = !panel;
		return;
	}
	if (!panel)
		return;
	if (code == BTN_DPAD_UP)
		chosen = (chosen + n_params) % (n_params + 1);
	else if (code == BTN_DPAD_DOWN)
		chosen = (chosen + 1) % (n_params + 1);
	else if (chosen == n_params && code == BTN_DPAD_RIGHT) {
		core_restart();
		panel = 0;
	}
	if (chosen == n_params)
		return;
	if (code == BTN_DPAD_LEFT)
		v -= p->step;
	else if (code == BTN_DPAD_RIGHT)
		v += p->step;
	else if (code == BTN_START)
		v = p->def;
	change(p, v);
}

#define PITCH	((SIZE - 30) / (n_params + 1))

static void draw_panel(struct buf *b)
{
	char s[40];

	for (int y = 8; y < 28 + (n_params + 1) * PITCH; y++)
		for (int x = 48; x < 408; x++)
			b->px[(size_t)y * b->stride + x] = 0x10121a;
	for (int i = 0; i < n_params; i++) {
		uint32_t c = i == chosen ? 0xffd060 : 0xc0c0c8;

		snprintf(s, sizeof(s), "%c%-11s%7g%s", i == chosen ? '>' : ' ', params[i].name,
			 *params[i].v, *params[i].v == params[i].def ? "" : " :");
		draw_text(b->px, b->stride, 60, 20 + i * PITCH, 3, c, s);
	}
	draw_text(b->px, b->stride, 60, 20 + n_params * PITCH, 3,
		  chosen == n_params ? 0xffd060 : 0xc0c0c8,
		  chosen == n_params ? ">restart game  >" : " restart game");
}

/* --- the picker --- */

static int game, disc[GAMES];	/* what is chosen */
static struct {
	int down, axis;		/* a finger; 1 along the games, 2 along the discs */
	float x, y, x0, y0;	/* on the screen */
	float at, speed;	/* how far the covers are slid, pixels; and a second */
	int64_t t;
} pick;

static int art_of(int g, int d)
{
	for (int i = 0; i < g; i++)
		d += games[i].discs;
	return d;
}

/* The one before (-1) or after (1), or -1. */
static int beside(int way)
{
	int d = disc[game] + (pick.axis == 2 ? way : 0), g = game + (pick.axis == 1 ? way : 0);

	if (g < 0 || g >= GAMES)
		return -1;
	if (g != game)
		d = disc[g];
	return d < 0 || d >= games[g].discs ? -1 : art_of(g, d);
}

static void pick_moved(void)
{
	float u, v, to;
	int64_t t = now_us();

	draw_to_cover(pick.x - pick.x0, pick.y - pick.y0, &u, &v);
	if (!pick.axis && fmaxf(fabsf(u), fabsf(v)) > 12)
		pick.axis = fabsf(u) > fabsf(v) ? 1 : 2;
	if (!pick.axis)
		return;
	to = pick.axis == 1 ? u : v;
	if (beside(to < 0 ? 1 : -1) < 0)
		to *= .25f;		/* nothing there: it gives a little */
	if (t > pick.t)
		pick.speed += ((to - pick.at) / ((t - pick.t) / 1e6f) - pick.speed) * .5f;
	pick.at = to;
	pick.t = t;
}

static void pick_let_go(void)
{
	int way = pick.at < 0 ? 1 : -1;

	pick.down = 0;
	if (!pick.axis || beside(way) < 0)
		return;
	if (fabsf(pick.at) < conf.swipe && !(pick.speed * -way > 500 && fabsf(pick.at) > 20))
		return;
	if (pick.axis == 1)
		game += way;
	else
		disc[game] += way;
	pick.at += way * (SIZE + GAP);	/* it is the chosen one that slides now */
}

/* 1 while something moves. */
static int pick_step(int64_t t)
{
	static int64_t last;
	float dt = fminf(.05f, (t - last) / 1e6f);

	last = t;
	if (pick.down)
		return pick.axis != 0;
	if (pick.at == 0)
		return 0;
	pick.at *= expf(-dt / .055f);
	if (fabsf(pick.at) < .5f)
		pick.at = 0;
	return 1;
}

/* --- */

static int find_input(const char *want)
{
	for (int i = 0; i < 16; i++) {
		char path[32], name[64] = "";
		int fd, clk = CLOCK_MONOTONIC;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		ioctl(fd, EVIOCGNAME(sizeof(name)), name);
		if (!strcmp(name, want)) {
			ioctl(fd, EVIOCSCLOCKID, &clk);
			return fd;
		}
		close(fd);
	}
	return -1;
}

static const struct { int code, id; } pad_map[] = {
	/* the kernel names these two by their letters: A is on the right, B below */
	{ BTN_SOUTH, RETRO_DEVICE_ID_JOYPAD_A }, { BTN_EAST, RETRO_DEVICE_ID_JOYPAD_B },
	{ BTN_NORTH, RETRO_DEVICE_ID_JOYPAD_X }, { BTN_WEST, RETRO_DEVICE_ID_JOYPAD_Y },
	{ BTN_DPAD_UP, RETRO_DEVICE_ID_JOYPAD_UP }, { BTN_DPAD_DOWN, RETRO_DEVICE_ID_JOYPAD_DOWN },
	{ BTN_DPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_LEFT }, { BTN_DPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_RIGHT },
	{ BTN_SELECT, RETRO_DEVICE_ID_JOYPAD_SELECT }, { BTN_START, RETRO_DEVICE_ID_JOYPAD_START },
	{ BTN_TL, RETRO_DEVICE_ID_JOYPAD_L }, { BTN_TR, RETRO_DEVICE_ID_JOYPAD_R },
	{ BTN_TL2, RETRO_DEVICE_ID_JOYPAD_L2 }, { BTN_TR2, RETRO_DEVICE_ID_JOYPAD_R2 },
};

static struct frame frame;
static struct slide slide;
static struct buf *target;
static void draw_job(int y0, int y1)
{
	draw_rows(&frame, target->px, target->stride, y0, y1);
}
static void slide_job(int y0, int y1)
{
	draw_slide(&slide, target->px, target->stride, y0, y1);
}

int main(int argc, char **argv)
{
	int verbose = 0, no_gyro = 0;
	struct sigaction sa = { .sa_handler = on_signal };
	enum { HALL, PAD, TOUCH, INPUTS };
	struct pollfd in[INPUTS];
	int closed, back = 1, gyro, redraw = 1, frames = 0, late = 0;
	int64_t flipped = 0, checked = 0, cost = 0, worst = 0, began = 0, start = now_us();
	int64_t newest = 0;
	enum lid_state was;
	unsigned int read_at = 0, pad = 0;
	const char *so = getenv("SPINDLE_CORE");
	struct scene scene;
	struct stat st;
	cpu_set_t cpus;
	pthread_t th;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v")) {
			verbose = 1;
		} else if (!strcmp(argv[i], "-n")) {
			no_gyro = 1;
		} else {
			fprintf(stderr, "usage: spindle [-v] [-n]\n");
			return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	conf_defaults();
	if (stat(CONF, &st)) {
		conf_load(CONF_M3);
		conf_save(CONF);
	}
	conf_check();
	in[HALL].fd = hall_open(&closed);	/* and the volume keys */
	if (in[HALL].fd < 0)
		return 1;
	in[PAD].fd = find_input("gpio-keys-gamepad");
	in[TOUCH].fd = find_input("Goodix Capacitive TouchScreen");
	for (int i = 0; i < INPUTS; i++)
		in[i].events = POLLIN;

	/* the emulator's thread first, as this one gives up the big cores */
	if (core_start(so ? so : CORE, SAVES))
		return 1;
	CPU_ZERO(&cpus);
	for (int i = 0; i < 6; i++)
		CPU_SET(i, &cpus);
	sched_setaffinity(0, sizeof(cpus), &cpus);
	for (int i = 1; i < WORKERS; i++)
		pthread_create(&th, NULL, worker, NULL);
	draw_init(run, art, ARTS);
	display_open();
	rumble_start();

	/* where it was left */
	for (int i = 0; i < GAMES; i++) {
		int64_t when = 0;
		int d = core_last_disc(&games[i], &when);

		disc[i] = d < 0 ? 0 : d;
		if (d >= 0 && when > newest) {
			newest = when;
			game = i;
		}
	}
	lid_init(&lid, &conf.lid, closed, now_us());
	scene_init(&scene, &lid, now_us());
	scene.ready = 0;
	scene.t_game = 0;
	was = lid.state;
	if (!closed)
		core_want(&games[game], disc[game]);
	gyro = !no_gyro && !imu_start() && !pthread_create(&th, NULL, watch_imu, NULL);
	if (verbose)
		printf("ready after %.1f s, gyro %s\n", (now_us() - start) / 1e6, gyro ? "on" : "missing");

	while (!stop) {
		struct input_event ev;
		struct lid l;
		int64_t t, seen, wait;
		int sliding = 0;

		/* a touch into the frame, so the lid is read as late as may be;
		 * in the game, until the core is likely done with this one */
		t = now_us();
		wait = flipped + (scene.game >= 1 && !panel ? 9 : conf.wait_ms) * 1000;
		if (flipped && t < wait)
			usleep(wait - t);

		while (read(in[HALL].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			if (ev.type == EV_KEY && ev.value &&
			    (ev.code == KEY_VOLUMEUP || ev.code == KEY_VOLUMEDOWN))
				for (int i = 0; i < n_params; i++)
					if (params[i].v == &conf.volume)
						change(&params[i], conf.volume +
						       (ev.code == KEY_VOLUMEUP ? 1 : -1));
			if (ev.type != EV_SW || ev.code != SW_LID)
				continue;
			pthread_mutex_lock(&lid_lock);
			lid_hall(&lid, ev.input_event_sec * 1000000LL + ev.input_event_usec,
				 ev.value);
			pthread_mutex_unlock(&lid_lock);
			redraw = 1;
			pick.down = pick.axis = 0;
			pick.at = 0;
			if (ev.value)
				panel = 0;
			else
				core_want(&games[game], disc[game]);
		}
		while (in[PAD].fd >= 0 && read(in[PAD].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			if (ev.type != EV_KEY)
				continue;
			for (size_t i = 0; i < sizeof(pad_map) / sizeof(pad_map[0]); i++)
				if (pad_map[i].code == ev.code)
					pad = ev.value ? pad | 1u << pad_map[i].id :
							 pad & ~(1u << pad_map[i].id);
			if (!ev.value)
				continue;
			/* the shoulders are in reach with the lid closed */
			if (ev.code != BTN_TL && ev.code != BTN_TR && ev.code != BTN_TL2 &&
			    ev.code != BTN_TR2 && ev.code != BTN_THUMBR) {
				pthread_mutex_lock(&lid_lock);
				lid_button(&lid, now_us());
				pthread_mutex_unlock(&lid_lock);
			}
			if (lid.state != LID_CLOSED)
				press(ev.code);
		}
		while (in[TOUCH].fd >= 0 && read(in[TOUCH].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			static int begun, ended;

			if (ev.type == EV_ABS && ev.code == ABS_X)
				pick.x = ev.value;
			else if (ev.type == EV_ABS && ev.code == ABS_Y)
				pick.y = ev.value;
			else if (ev.type == EV_KEY && ev.code == BTN_TOUCH)
				*(ev.value ? &begun : &ended) = 1;
			if (ev.type != EV_SYN || lid.state != LID_CLOSED) {
				if (ev.type == EV_SYN)
					begun = ended = 0;
				continue;
			}
			if (begun) {
				pick.down = 1;
				pick.axis = 0;
				pick.at = pick.speed = 0;
				pick.x0 = pick.x;
				pick.y0 = pick.y;
				pick.t = now_us();
			}
			if (pick.down)
				pick_moved();
			if (ended && pick.down)
				pick_let_go();
			begun = ended = 0;
			redraw = 1;
		}
		t = now_us();
		if (t - checked > 500000) {
			struct timespec old = conf_time;

			conf_keep(lid.state == LID_CLOSED);
			if (!unsaved)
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
		scene.ready = core_ready();
		scene_frame(&scene, &l, t, seen, &frame);
		frame.art = art_of(game, disc[game]);

		hurry(l.state == LID_OPENING || (l.state == LID_OPEN && frame.game < 1) || pick.down);
		core_run(l.state != LID_CLOSED && scene.t_game);
		core_pad(panel || l.state == LID_CLOSED ? 0 : pad);
		audio_level(conf.volume < 1 || l.state == LID_CLOSED ? 0 :
			    frame.game * powf(10, (conf.volume - 17) * 3 / 20));
		rumble_set(l.state == LID_CLOSED ? 0 :
			   fmaxf(frame.rumble, frame.game * conf.game_rumble * core_rumble()));

		if (verbose && l.state == LID_OPEN && was == LID_OPENING)
			printf("open: %.1f deg, %.1f before the hall, %.0f ms after it%s, top %.0f deg/s; "
			       "%d frames, %d late, %u gyro readings, drawing %.1f ms, worst %.1f\n",
			       l.angle, l.release, (l.t_state - began) / 1e3,
			       l.canned ? " (made up)" : "", l.peak, frames, late, l.n - read_at,
			       frames ? cost / 1e3 / frames : 0, worst / 1e3);
		if (verbose && l.state == LID_CLOSED && was != LID_CLOSED) {
			struct core_stats c;

			core_stats(&c);
			printf("closed%s: %d frames, %d late, drawing %.1f ms, worst %.1f; game %d frames, "
			       "%.1f ms, worst %.1f, %d too slow, %d behind, sound ran dry %d times\n",
			       was == LID_OPENING ? " before it was open" : "",
			       frames, late, frames ? cost / 1e3 / frames : 0, worst / 1e3,
			       c.frames, c.frames ? c.ms / c.frames : 0, c.worst, c.slow, c.late, c.gaps);
		}
		if (l.state != LID_CLOSED && l.state != was) {
			began = l.t_state;
			read_at = l.n;
			frames = late = 0;
			cost = worst = 0;
		}
		was = l.state;

		if (l.state == LID_CLOSED && scene.settled)
			sliding = pick_step(t);
		if (l.state == LID_CLOSED && frame.still && !redraw && !sliding) {
			/* a still picture: sleep until something happens */
			flipped = 0;
			poll(in, INPUTS, 200);
			continue;
		}
		redraw = 0;
		target = &bufs[back];
		draw_ready();
		draw_game(core_picture());
		if (l.state == LID_CLOSED && scene.settled) {
			slide.a = frame.art;
			slide.b = pick.at ? beside(pick.at < 0 ? 1 : -1) : -1;
			slide.u = pick.axis == 1 ? pick.at : 0;
			slide.v = pick.axis == 2 ? pick.at : 0;
			run(slide_job);
		} else {
			run(draw_job);
		}
		if (panel)
			draw_panel(target);
		seen = now_us() - t;
		cost += seen;
		if (seen > worst)
			worst = seen;
		t = show(target);
		/* a refresh missed by the drawing is still one for the game */
		core_tick(flipped ? fmaxf(1, lrintf((float)(t - flipped) / period)) : 1);
		if (flipped && t - flipped > period * 3 / 2)
			late++;
		frames++;
		flipped = t;
		back = !back;
	}
	conf_keep(1);
	rumble_set(0);
	hurry(0);
	core_stop();
	if (gyro) {
		pthread_join(th, NULL);
		imu_stop();
	}
	return 0;
}
