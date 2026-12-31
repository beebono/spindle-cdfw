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
#include <ctype.h>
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

#include "art.h"
#include "audio.h"
#include "battery.h"
#include "core.h"
#include "imu.h"
#include "juke.h"
#include "libretro.h"
#include "menu.h"
#include "music.h"
#include "rumble.h"
#include "scene.h"

#define CONF	"/games/spindle.conf"
#define CONF_M3	"/games/spin.conf"	/* the prototype's */
#define SAVES	"/games/saves"
#define CORE	"/usr/lib/libretro/arq_psx_libretro.so"
#define WORKERS	6		/* threads that draw, with the main one: on the small
				 * cores, as the big ones run the game */

#define SLICES	24		/* pieces of a picture they share out */

/* where games are looked for: the console's own storage, then an SD card */
static const char *const roots[] = { "/games", "/media/sd" };
#define ROOTS (int)(sizeof(roots) / sizeof(roots[0]))

#define BACKLIGHT "/sys/class/backlight/backlight"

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
static struct drm_mode_crtc screen;	/* what it is set to while it is on */
static uint32_t screen_conn;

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
	screen = set;
	screen_conn = conns[0];
	screen.set_connectors_ptr = (uintptr_t)&screen_conn;
}

/* All of it, not just its light. Coming back on takes a third of a second. */
static void display_power(int on)
{
	static int off;
	struct drm_mode_crtc none = { .crtc_id = crtc };

	if (off == !on)
		return;
	if (ioctl(card, DRM_IOCTL_MODE_SETCRTC, on ? &screen : &none)) {
		perror("the display's power");
		if (on)
			die("the display does not come back");
		return;
	}
	off = !on;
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

/* Locked, with the music playing on: nobody looks and little is to be done. The sensor's
 * readings alone take 40 mA. Both threads below follow this in their own time.
 * SUSPENDING is for the whole system: it sees to the cores itself. */
static enum { AWAKE, DOZING, SUSPENDING } asleep;
static int imu_off;
static int64_t woke;
static pthread_mutex_t night = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dawn = PTHREAD_COND_INITIALIZER;

static void sleep_deeper(int on)
{
	pthread_mutex_lock(&night);
	if (on != (int)asleep) {
		asleep = on;
		if (!on)
			woke = now_us();
		pthread_cond_broadcast(&dawn);
	}
	pthread_mutex_unlock(&night);
	audio_drowsy(on == DOZING);
}

static void cores(int on)
{
	for (int i = 2; i < 8; i++) {
		char path[60];
		FILE *f;

		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", i);
		f = fopen(path, "w");
		if (f) {
			fprintf(f, "%d", on);
			fclose(f);
		}
	}
}

/* The system's deep sleep, until the power key, or the lid as it opens. The game is to have
 * stopped by now. */
static void suspend(int gyro, int verbose)
{
	int64_t t = now_us();
	int failed = 1;
	FILE *f;

	sleep_deeper(SUSPENDING);
	audio_rest(1);
	while (gyro && !imu_off && now_us() - t < 1500000)
		usleep(5000);
	if (verbose)
		printf("suspending, %.0f ms after the key\n", (now_us() - t) / 1e3);
	f = fopen("/sys/power/state", "w");
	if (f) {
		failed = fputs("mem", f) < 0;
		failed |= fclose(f) != 0;
	}
	if (failed)
		perror("suspending");
	if (verbose)
		printf("awake again\n");
	audio_rest(0);
	sleep_deeper(AWAKE);
}

/* All but two of the cores go. It takes too long for the main thread. */
static void *watch_cores(void *arg)
{
	int off = 0;

	(void)arg;
	pthread_mutex_lock(&night);
	for (;;) {
		if (off == (asleep == DOZING)) {
			pthread_cond_wait(&dawn, &night);
			continue;
		}
		off = asleep == DOZING;
		pthread_mutex_unlock(&night);
		cores(!off);
		pthread_mutex_lock(&night);
	}
	return NULL;
}

/* For the gyro's thread: 1 if the night has passed. */
static int slept(void)
{
	int was;

	pthread_mutex_lock(&night);
	was = asleep;
	if (was)
		imu_stop();
	imu_off = was;
	while (asleep && !stop)
		pthread_cond_wait(&dawn, &night);
	imu_off = 0;
	pthread_mutex_unlock(&night);
	if (was && !stop)
		imu_start();
	return was;
}

static void *watch_imu(void *arg)
{
	int bad = 0;		/* readings missed in a row */

	(void)arg;
	while (!stop) {
		int16_t z;
		int64_t t;
		int tries;

		if (slept()) {
			bad = 0;
			continue;
		}
		if (imu_sample(GYRO_Z, 1, &z, &t, &tries)) {
			/* openings are made up for as long as it is silent */
			if (++bad == 20)
				fprintf(stderr, "spindle: the gyro stopped\n");
			if (bad >= 20)
				usleep(200000);
			if (bad >= 20 && bad % 25 == 0) {	/* every 5 s */
				imu_stop();
				imu_start();
			}
			continue;
		}
		if (bad >= 20)
			fprintf(stderr, "spindle: the gyro is back\n");
		bad = 0;
		if (tries < 4) {
			pthread_mutex_lock(&lid_lock);
			lid_gyro(&lid, t, z / GYRO_LSB);
			pthread_mutex_unlock(&lid_lock);
		}
		/* Asking without a pause takes 50 mA. Nothing is to be followed
		 * until it shuts, or from there until it moves. */
		if (lid.state == LID_OPEN ||
		    (lid.state == LID_CLOSED && fabsf(z / GYRO_LSB) < conf.lid.moving))
			usleep(10000);
	}
	return NULL;
}

/* --- settings --- */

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

void conf_change(const struct param *p, float v)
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

/* The driver's steps are even to the eye already. */
static void backlight(float percent)
{
	static float was = -1;
	static int most;
	FILE *f;

	if (percent == was)
		return;
	was = percent;
	if (!most && (f = fopen(BACKLIGHT "/max_brightness", "r"))) {
		if (fscanf(f, "%d", &most) != 1)
			most = 0;
		fclose(f);
	}
	f = most ? fopen(BACKLIGHT "/brightness", "w") : NULL;
	if (f)
		fprintf(f, "%ld\n", lrintf(most * percent / 100));
	if (!f || fclose(f))
		perror("backlight");
}

/* --- the picker --- */

static struct library lib;
static struct art *arts;	/* of every disc, in the library's order */
static int game, *disc;		/* what is chosen: a game, and of each its disc */
/* The discs that can be put into a game that takes others': all there are, by title, and
 * those of them that one takes. They come after its own ones, the last used first. */
static struct disc *guests;
static int n_guests, guest_art;	/* the first one's id */
static struct guest_list { int *at, n; } *takes;	/* of each game; none before it was started */
static struct {
	int down, axis;		/* a finger; 1 along the games, 2 along the discs */
	float x, y, x0, y0;	/* on the screen */
	float at;		/* how far the chosen cover is from its place, pixels */
	float caught;		/* the same, when the finger came down */
	int from;		/* a letter skipped: the picture that leaves, else -1 */
	struct { float to; int64_t t; } trace[8];	/* the finger, lately */
	unsigned int traced;
	float far, secs, lean;	/* a glide: how far, how long, how fast at first */
	int64_t t;		/* and when it began */
	float push;		/* the speed that sent them, forwards; pixels a second */
	int goal;		/* where they were going when touched, in steps */
	int64_t t_down;
} pick = { .from = -1 };

#define STEP	(SIZE + GAP)	/* from one cover to the next */

static int discs_of(int g)
{
	return lib.game[g].discs + takes[g].n;
}

static const struct disc *disc_at(int g, int d)
{
	const int own = lib.game[g].discs;

	return d < own ? &lib.game[g].disc[d] : &guests[takes[g].at[d - own]];
}

static int art_of(int g, int d)
{
	if (g < lib.n && d >= lib.game[g].discs)
		return guest_art + takes[g].at[d - lib.game[g].discs];
	for (int i = 0; i < g; i++)
		d += lib.game[i].discs;
	return d;
}

/* The disc some way from the chosen one, or -1. */
static int beside(int games, int discs)
{
	int g = game + games, d;

	if (g < 0 || g >= lib.n)
		return -1;
	d = disc[g] + discs;
	return d < 0 || d >= discs_of(g) ? -1 : art_of(g, d);
}

/* The one some steps from the chosen one, along the way they are being slid. */
static int along(int steps)
{
	return pick.axis == 2 ? beside(0, steps) : beside(steps, 0);
}

/* Whether another's disc is chosen: they are a long row too, of discs. */
static int among_guests(void)
{
	return lib.n && disc[game] >= lib.game[game].discs;
}

/* Titles are sorted without regard to case; all before A count as one letter,
 * and so do all after Z. */
static int letter(int i)
{
	int c = tolower((unsigned char)(among_guests() ? disc_at(game, i) : &lib.game[i].disc[0])->title[0]);

	return c < 'a' ? 'a' - 1 : c > 'z' ? 'z' + 1 : c;
}

/* The first game, or guest, of the next letter; or back to the first of this one, and
 * from there of the one before. The chosen one if there is none. */
static int by_letter(int way)
{
	const int guest = among_guests(), first = guest ? lib.game[game].discs : 0;
	const int end = guest ? discs_of(game) : lib.n, now = guest ? disc[game] : game;
	int i = now;

	if (way > 0) {
		while (i < end && letter(i) == letter(now))
			i++;
		return i < end ? i : now;
	}
	if (i > first)
		i--;
	while (i > first && letter(i - 1) == letter(i))
		i--;
	return i;
}

/* The left or upper one of the two covers in view, in steps from the chosen. */
static int in_view(void)
{
	return floorf(-pick.at / STEP);
}

/* Has the pictures ready that come into view next, and keeps those that are. */
static int mix_next(void);
static void look_ahead(void)
{
	int ids[9], n = 0, view = in_view();

#define WANT(id) do { if (n < 9 && (ids[n] = (id)) >= 0) n++; } while (0)
	if (!lib.n) {
		ids[n++] = 0;
	} else {
		WANT(beside(0, 0));
		WANT(mix_next());
		if (view < -1 || view > 0) {	/* a long glide */
			int way = view < 0 ? 1 : -1;

			WANT(along(view));
			WANT(along(view + 1));
			WANT(along(view + (way > 0 ? 2 : -1)));
			WANT(along(view + (way > 0 ? 3 : -2)));
			WANT(along(-way));
			WANT(along(way));
		} else {
			if (pick.from >= 0)
				WANT(pick.from);
			if (among_guests()) {
				WANT(beside(0, 1));
				WANT(beside(0, -1));
				WANT(beside(0, by_letter(1) - disc[game]));
				WANT(beside(0, by_letter(-1) - disc[game]));
				WANT(beside(0, 2));
				WANT(beside(0, -2));
			}
			WANT(beside(1, 0));
			WANT(beside(-1, 0));
			if (!among_guests()) {
				WANT(beside(by_letter(1) - game, 0));
				WANT(beside(by_letter(-1) - game, 0));
			}
			WANT(beside(0, 1));
			WANT(beside(0, -1));
			WANT(beside(2, 0));
			WANT(beside(-2, 0));
		}
	}
#undef WANT
	art_focus(ids, n);
}

/* --- music --- */

static enum { GAMES, JUKE, BOTH } mode;	/* what the library is of */
static struct music_now tune;	/* as of this frame */
static enum { NOT_DUE, WHEN_DOWN, WHEN_READ } due;	/* when it is to start */
static int64_t browse_to;	/* the covers are looked through until then */
static int64_t played;		/* when it last did */

/* Leaves the discs with two or more tracks; one is mostly silence, a filler. */
static void only_music(struct library *l)
{
	int games = 0;

	for (int i = 0; i < l->n; i++) {
		struct game *g = &l->game[i];
		int n = 0;

		for (int k = 0; k < g->discs; k++)
			if ((g->disc[k].tunes = music_tunes(g->disc[k].path)) > 1)
				g->disc[n++] = g->disc[k];
		memset(&g->disc[n], 0, (g->discs - n) * sizeof(g->disc[0]));
		g->discs = n;
		if (n)
			l->game[games++] = *g;
	}
	l->n = games;
}

/* Finds the disc whose music it is; 0 if it is not listed. */
static int tune_at(int *g, int *d)
{
	for (*g = 0; *tune.path && *g < lib.n; ++*g)
		for (*d = 0; *d < lib.game[*g].discs; ++*d)
			if (!strcmp(lib.game[*g].disc[*d].path, tune.path))
				return 1;
	return 0;
}

static int fade_ms(void)
{
	return conf.crossfade >= .5f ? conf.cross_ms : 20;
}

/* Whether a game is there for its music: in the juke all are, else the albums. */
static int is_music(int g)
{
	return g >= 0 && g < lib.n && (mode == JUKE || lib.game[g].album);
}

/* --- everything in a random order --- */

static struct { short g, d, track; } *mix;	/* of all music listed */
static int mix_n, mix_at;

static int mix_is(int i)
{
	return i >= 0 && i < mix_n && mix[i].g < lib.n && mix[i].d < lib.game[mix[i].g].discs &&
	       !strcmp(lib.game[mix[i].g].disc[mix[i].d].path, tune.path);
}

/* What plays now comes first. */
static void mix_make(void)
{
	int g0, d0 = 0, room = 0;

	free(mix);
	mix = NULL;
	mix_n = mix_at = 0;
	if (!tune_at(&g0, &d0))
		g0 = -1;
	for (int g = 0; g < lib.n; g++)
		for (int d = 0; is_music(g) && d < lib.game[g].discs; d++)
			for (int k = 0; k < lib.game[g].disc[d].tunes; k++) {
				int to;

				if (mix_n == room) {
					void *more = realloc(mix, (room = room * 2 + 512) * sizeof(*mix));

					if (!more)
						return;
					mix = more;
				}
				/* each into a random place of those so far */
				to = rand() % (mix_n + 1);
				mix[mix_n] = mix[to];
				mix[to].g = g;
				mix[to].d = d;
				mix[to].track = k;
				mix_n++;
			}
	for (int i = 0; i < mix_n; i++)
		if (mix[i].g == g0 && mix[i].d == d0 && mix[i].track == tune.listed) {
			__typeof__(*mix) first = mix[i];

			mix[i] = mix[0];
			mix[0] = first;
			break;
		}
}

/* The next or the previous one; 0 if that was all. */
static int mix_step(int way, int by_hand)
{
	if (!mix_is(mix_at))
		mix_make();
	if (!mix_n || (way < 0 && !mix_at))
		return 0;
	mix_at += way;
	if (mix_at >= mix_n) {
		mix_at--;
		if (!by_hand && lrintf(conf.repeat) != 2)
			return 0;
		mix_make();
		mix_at = mix_n > 1;
	}
	music_load(lib.game[mix[mix_at].g].disc[mix[mix_at].d].path, 20, mix[mix_at].track);
	music_now(&tune);
	due = WHEN_READ;
	return 1;
}

/* The disc that comes next, for its picture; or -1. */
static int mix_next(void)
{
	return conf.shuffle > 1.5f && mix_is(mix_at) && mix_at + 1 < mix_n ?
	       art_of(mix[mix_at + 1].g, mix[mix_at + 1].d) : -1;
}

static void skip(int way)
{
	if (!tune.loaded)
		return;
	if (conf.shuffle < 1.5f)
		music_skip(way);
	else if ((way < 0 && tune.pos >= 3) || !mix_step(way, 1))
		music_seek(0);
}

/* The next of the three, for a button. */
static void cycle(float *v)
{
	for (int i = 0; i < n_params; i++)
		if (params[i].v == v)
			conf_change(&params[i], *v >= 2 ? 0 : *v + 1);
}

/* The chosen disc into the player, unless it is there. */
static void juke_put(int start)
{
	const char *path = lib.game[game].disc[disc[game]].path;

	if (strcmp(path, tune.path) || tune.failed) {
		const int n = conf.shuffle > 1.5f ? lib.game[game].disc[disc[game]].tunes : 0;

		mix_n = 0;
		music_load(path, fade_ms(), n ? rand() % n : -1);
		music_now(&tune);
		played = 0;
	}
	due = start;
}

static void juke_toggle(void)
{
	if (tune.playing) {
		music_play(0, 20);
	} else if (due != WHEN_READ && is_music(game)) {
		juke_put(WHEN_READ);
		browse_to = 0;
	}
}

/* Has the lid closed on a disc that is, or just was, playing. */
static int player_up(int64_t t)
{
	int g, d;

	if (mode == GAMES || !tune_at(&g, &d) || !is_music(g))
		return 0;
	if (juke_held() != JUKE_FREE)
		return 1;
	return t >= browse_to && !(pick.down && pick.axis) && !pick.at &&
	       (tune.playing || due == WHEN_READ || (tune.loaded && t - played < 10000000));
}

static void juke_seek(float by)
{
	if (tune.loaded)
		music_seek(fmaxf(0, tune.pos + by));
}

static void pick_letter(int way);

/* The shoulders act as they are let go, as both together are play and pause. */
static int held, both;
static void juke_key(int code, int down, int closed)
{
	const int bit = code == BTN_TL ? 1 : code == BTN_TR ? 2 : 0;

	if (bit && down) {
		held |= bit;
		if (held == 3) {
			both = 1;
			juke_toggle();
		}
	} else if (bit && held & bit) {
		held &= ~bit;
		if (!both && closed && !tune.playing && !player_up(now_us()))
			pick_letter(bit == 2 ? 1 : -1);
		else if (!both)
			skip(bit == 2 ? 1 : -1);
		if (!held)
			both = 0;
	} else if (!down) {
		return;
	} else if (code == BTN_TL2 || code == BTN_TR2) {
		juke_seek(code == BTN_TR2 ? 10 : -10);
	} else if (!closed && (code == BTN_DPAD_LEFT || code == BTN_DPAD_RIGHT)) {
		skip(code == BTN_DPAD_RIGHT ? 1 : -1);
	} else if (!closed && (code == BTN_B || code == BTN_START)) {	/* Cross */
		juke_toggle();
	} else if (!closed && code == BTN_WEST) {	/* Square, on the left */
		cycle(&conf.shuffle);
		mix_n = 0;
	} else if (!closed && code == BTN_NORTH) {	/* Triangle, at the top */
		cycle(&conf.repeat);
	}
}

static int by_name(const void *a, const void *b)
{
	const struct disc *x = a, *y = b;
	int d = strcasecmp(x->title, y->title);

	return d ? d : x->number != y->number ? x->number - y->number : strcmp(x->path, y->path);
}

/* Fills TAKES for G, which was started. The one at PATH comes first; that is 1 if it is there. */
static int take_guests(int g, const char *path)
{
	const struct game *to = &lib.game[g];
	struct guest_list *l = &takes[g];

	if (mode == JUKE || !to->swaps || to->discs == MAX_DISCS)
		return 0;
	if (!l->at)
		l->at = calloc(n_guests + 1, sizeof(*l->at));
	if (!l->at)
		die("the library");
	l->n = 0;
	for (int first = 1; first >= 0; first--)
		for (int i = 0; i < n_guests; i++) {
			const struct disc *d = &guests[i];
			int skip = (strcmp(d->path, path) == 0) != first ||
				   (to->swaps == ANY_GAME && d->album) || (to->swaps == ANY_MUSIC && d->tunes < 2);

			for (int k = 0; k < to->discs; k++)
				skip |= !strcmp(d->path, to->disc[k].path);
			if (!skip)
				l->at[l->n++] = i;
		}
	return l->n && !strcmp(guests[l->at[0]].path, path);
}

/* All that any game could take. The library is that of the games, with albums or without. */
static void find_guests(const struct library *of)
{
	struct library albums = { 0 };
	int music = 0, n = 0;

	free(guests);
	guests = NULL;
	n_guests = 0;
	for (int i = 0; i < of->n; i++) {
		music |= of->game[i].swaps == ANY_MUSIC;
		n_guests |= of->game[i].swaps;
	}
	if (!n_guests || mode == JUKE) {
		n_guests = 0;
		return;
	}
	if (mode == GAMES)
		library_albums(&albums, roots, ROOTS);
	for (int k = 0; k < 2; k++) {
		const struct library *l = k ? &albums : of;

		for (int i = 0; i < l->n; i++)
			n += l->game[i].discs;
	}
	guests = calloc(n + 1, sizeof(*guests));
	if (!guests)
		die("the library");
	n_guests = 0;
	for (int k = 0; k < 2; k++) {
		const struct library *l = k ? &albums : of;

		for (int i = 0; i < l->n; i++)
			for (int j = 0; j < l->game[i].discs; j++) {
				struct disc *d = &guests[n_guests++];

				*d = l->game[i].disc[j];
				if (l->game[i].discs == 1)
					d->number = 0;
				if (d->album)
					d->tunes = 2;	/* one song is an audio CD too */
				else if (music)
					d->tunes = music_tunes(d->path);
			}
	}
	library_free(&albums);
	qsort(guests, n_guests, sizeof(*guests), by_name);
}

/* The chosen disc into the drive, as the lid opens. */
static void put_in_drive(void)
{
	struct game g = lib.game[game];
	char path[PATH_LEN] = "";

	if (among_guests()) {
		g.disc[g.discs] = *disc_at(game, disc[game]);
		snprintf(path, sizeof(path), "%s", g.disc[g.discs].path);
		disc[game] = g.discs++;
		g.guest = 1;
	}
	core_want(&g, disc[game]);
	take_guests(game, path);	/* started now; and this one next to its own */
}

/* Look what is there. At the start, "first", goes to where it was left. */
static void take_library(int first)
{
	const int wanted = lrintf(conf.mode), other = wanted != (int)mode;
	const char *const empty = wanted == JUKE ? "NO MUSIC YET|COPY SOME INTO|THE MUSIC FOLDER" :
					 "NO GAMES YET|COPY THEM OVER|BY USB";
	struct library old = lib, found;
	struct art *old_arts = arts;
	int *old_disc = disc, was = game, n = 0, swaps = 0;
	struct guest_list *old_takes = takes;
	struct disc *old_guests;
	char (*old_guest)[PATH_LEN] = calloc(old.n + 1, PATH_LEN);
	int64_t newest = 0;

	library_scan(&found, roots, ROOTS);
	mode = wanted;
	if (mode == JUKE)
		only_music(&found);
	if (mode != GAMES)
		library_albums(&found, roots, ROOTS);
	for (int i = 0; i < found.n; i++)
		swaps |= found.game[i].swaps;
	/* what such games take may have changed all the same */
	if (!first && !other && found.n == old.n && !swaps &&
	    (!found.n || !memcmp(found.game, old.game, found.n * sizeof(*found.game)))) {
		lib.stamp = found.stamp;
		library_free(&found);
		free(old_guest);
		return;
	}
	for (int i = 0; old_guest && i < old.n; i++)
		if (old_disc[i] >= old.game[i].discs)
			strcpy(old_guest[i], guests[old_takes[i].at[old_disc[i] - old.game[i].discs]].path);
	old_guests = guests;	/* the pictures' names are in there, until art_set() is back */
	guests = NULL;
	find_guests(&found);
	for (int i = 0; i < found.n; i++)
		n += found.game[i].discs;
	arts = calloc(n + n_guests + 1, sizeof(*arts));
	disc = calloc(found.n + 1, sizeof(*disc));
	takes = calloc(found.n + 1, sizeof(*takes));
	if (!arts || !disc || !takes || !old_guest)
		die("the library");
	lib = found;
	game = 0;
	arts[0] = (struct art){ empty, 2, 1, 0, 1, PLAIN, "", "" };
	for (int i = 0, k = 0; i < lib.n; i++) {
		const struct game *g = &lib.game[i];
		unsigned int hash = 5381;
		int64_t when = 0;
		char guest[PATH_LEN] = "";
		int d = mode == JUKE || g->album ? -1 : core_last_disc(g, &when, guest);

		for (const char *p = g->name; *p; p++)
			hash = hash * 33 ^ (unsigned char)*p;
		if (first && d >= 0 && when > newest) {
			newest = when;
			game = i;
		}
		if (d >= 0 && !take_guests(i, guest) && d >= g->discs)
			d = 0;			/* it is gone */
		disc[i] = d < 0 ? 0 : d;
		for (int j = 0; !first && j < old.n; j++)
			if (!strcmp(old.game[j].name, g->name)) {
				if (*old_guest[j]) {
					if (d >= 0 && take_guests(i, old_guest[j]))
						disc[i] = g->discs;
				} else if (old_disc[j] < g->discs && !(other && d >= g->discs)) {
					disc[i] = old_disc[j];
				}
				if (j == was)
					game = i;
			}
		for (int j = 0; j < g->discs; j++)
			arts[k++] = (struct art){ g->disc[j].title, hash >> 4, j + 1, g->discs,
						  g->disc[j].number, g->swaps && mode != JUKE ? MULTI : PLAIN,
						  g->disc[j].cover, g->disc[j].label };
	}
	guest_art = n;
	for (int i = 0; i < n_guests; i++) {
		const struct disc *d = &guests[i];
		unsigned int hash = 5381;

		for (const char *p = d->title; *p; p++)
			hash = hash * 33 ^ (unsigned char)*p;
		arts[n + i] = (struct art){ d->title, hash >> 4, d->number ? d->number : 1,
					    d->number ? 2 : 1, d->number, SWAP, d->cover, d->label };
	}
	art_set(arts, n + n_guests);
	look_ahead();
	for (int i = 0; i < old.n; i++)
		free(old_takes[i].at);
	library_free(&old);
	free(old_takes);
	free(old_guests);
	free(old_guest);
	free(old_arts);
	free(old_disc);
	fprintf(stderr, "library: %d games, %d discs", lib.n, n);
	fprintf(stderr, n_guests ? ", %d to swap in\n" : "\n", n_guests);
}

/* Files come over USB at any time: look again once they have settled. */
static void watch_library(int64_t t)
{
	static uint64_t before;
	static int64_t last;
	uint64_t now;

	if (t - last < 2000000)
		return;
	last = t;
	now = library_stamp(roots, ROOTS);
	if (now != lib.stamp && now == before)
		take_library(0);
	before = now;
}

/* What is shown in the game's place when there is none. */
static const struct picture *message(const char *a, const char *b)
{
	static uint32_t px[540 * SIZE];
	static struct picture p = { SIZE, 540, SIZE * 4, 1, 4 / 3.f, 0, (uint8_t *)px };
	static const char *shown;

	if (shown != a) {
		shown = a;
		memset(px, 0, sizeof(px));
		draw_text(px, SIZE, (SIZE - (int)strlen(a) * 32) / 2, 220, 8, 0xc8ccd8, a);
		draw_text(px, SIZE, (SIZE - (int)strlen(b) * 16) / 2, 300, 4, 0x70768a, b);
	}
	return &p;
}

/* Chooses the one that is mostly in view, wherever they are gliding to. */
static void pick_catch(void)
{
	if (pick.at && pick.axis && pick.from < 0) {
		int steps = lrintf(-pick.at / STEP);

		*(pick.axis == 2 ? &disc[game] : &game) += steps;
		pick.at += steps * STEP;
	} else {
		pick.at = 0;
		pick.axis = 0;
	}
	pick.from = -1;
	pick.far = 0;
	look_ahead();
}

static void pick_touched(int64_t t)
{
	const int *chosen = lib.n && pick.axis == 2 ? &disc[game] : &game, was = *chosen;
	const int moving = pick.far && fabsf(pick.at) > 20 && pick.axis;

	/* swiping on before they stop builds up speed */
	pick.push = moving ? pick.push * expf(-fmaxf(0, t - pick.t) / 400000.f) : 0;
	pick_catch();
	pick.goal = was - *chosen;
	pick.t_down = t;
	pick.down = 1;
	pick.caught = pick.at;
	pick.x0 = pick.x;
	pick.y0 = pick.y;
	pick.traced = 0;
}

/* T is when the finger was there. */
static void pick_moved(int64_t t)
{
	float u, v, to;

	draw_to_cover(pick.x - pick.x0, pick.y - pick.y0, &u, &v);
	if (!pick.axis && fmaxf(fabsf(u), fabsf(v)) > 12)
		pick.axis = fabsf(u) > fabsf(v) ? 1 : 2;
	to = pick.axis == 2 ? v : u;
	pick.trace[pick.traced % 8].to = to;
	pick.trace[pick.traced++ % 8].t = t;
	if (!pick.axis)
		return;
	to += pick.caught;
	if (along(to < 0 ? 1 : -1) < 0)
		to *= .25f;		/* nothing there: it gives a little */
	pick.at = to;
	look_ahead();
}

/* The finger's speed over its last 50 ms, pixels a second. */
static float pick_speed(int64_t t)
{
	int last = pick.traced - 1, i = last;

	if (last < 0 || t - pick.trace[last % 8].t > 60000)
		return 0;	/* it had come to rest */
	while (i > 0 && last - i < 7 && pick.trace[last % 8].t - pick.trace[i % 8].t < 50000)
		i--;
	if (pick.trace[last % 8].t - pick.trace[i % 8].t < 4000)
		return 0;
	return (pick.trace[last % 8].to - pick.trace[i % 8].to) * 1e6f /
	       (pick.trace[last % 8].t - pick.trace[i % 8].t);
}

/* The further one of two, going that way. */
static int further(int way, int a, int b)
{
	return (a > b) == (way > 0) ? a : b;
}

/* Lets them glide to the chosen one's place, from SPEED forwards: as fast as
 * the finger at first, so that nothing jumps, and ever slower towards the end. */
static void pick_glide(float speed, int64_t t)
{
	const float far = fabsf(pick.at), most = .35f + .2f * far / STEP;

	pick.far = pick.at;
	pick.lean = 0;
	pick.secs = .3f;
	if (speed * pick.at > 0) {
		speed = fabsf(speed);
		pick.secs = fmaxf(.25f, fminf(most, 3 * far / speed));
		pick.lean = fminf(3, speed * pick.secs / far);	/* more would overshoot */
	}
	pick.t = t;
}

/* How many games a speed carries them past, the last swipes' included. One that
 * is a hard flick by the finger's own speed gets some more. */
static float pick_reach(float total, float own)
{
	return powf(total / conf.flick, 1.74f) +
	       conf.loose * fmaxf(0, fminf(1, (own / conf.flick - 1) / .4f));
}

/* Onwards to the next one, or past several: the faster the further. */
static void pick_let_go(int64_t t, int verbose)
{
	/* all forwards, and places in steps from the chosen one */
	const float speed = -pick_speed(t), p = -pick.at / STEP, c = -pick.caught / STEP;
	const int way = speed < 0 ? -1 : 1;
	float moved, total = fabsf(speed);
	int steps = 0;

	pick.down = 0;
	if (!pick.axis || !pick.traced) {
		pick.push = 0;
		if (pick.at)
			pick_glide(0, t);
		return;
	}
	moved = -pick.trace[(pick.traced - 1) % 8].to;
	if (fabsf(moved) > 20 && total > 500) {
		int on = pick.push * way > 0 && t - pick.t_down < 300000;

		steps = way > 0 ? ceilf(p) : floorf(p);
		if (on)
			total = fminf(20000, total + fabsf(pick.push) * conf.build_up);
		if (moved * way > 0)	/* and not a drag thrown back */
			steps = further(way, steps, on ? pick.goal + way :
					way > 0 ? (int)floorf(c) + 1 : (int)ceilf(c) - 1);
		if (pick.axis == 1 || takes[game].n)
			steps = further(way, steps, lrintf(p + way * pick_reach(total, fabsf(speed))));
		pick.push = way * total;
	} else {
		if (pick.caught) {
			steps = lrintf(p);
		} else {
			steps = fabsf(p);
			steps += (fabsf(p) - steps) * STEP >= conf.swipe;
			steps = p < 0 ? -steps : steps;
		}
		pick.push = total = 0;
	}
	while (steps && along(steps) < 0)
		steps += steps < 0 ? 1 : -1;
	if (verbose)
		printf("swipe: %.0f pixels, %.0f a second, %.0f with the last: %+d\n",
		       fabsf(moved), fabsf(speed), total, steps);
	if (pick.axis == 1)
		game += steps;
	else
		disc[game] += steps;
	pick.at += steps * STEP;	/* it is the chosen one that slides now */
	/* they have been under way since the finger was last seen */
	pick_glide(way * total, fmaxf(pick.trace[(pick.traced - 1) % 8].t - t, -20000) + t);
	look_ahead();
}

/* L1 and R1: the old cover leaves and the new one comes, however far it is. */
static void pick_letter(int way)
{
	int to;

	if (!lib.n || pick.down)
		return;
	pick_catch();
	to = by_letter(way);
	pick.axis = among_guests() ? 2 : 1;
	if (to == (among_guests() ? disc[game] : game)) {
		pick.at = way * -40;	/* nothing there: it gives a little */
	} else {
		pick.from = beside(0, 0);
		pick.at = way * STEP;
		*(pick.axis == 2 ? &disc[game] : &game) = to;
	}
	look_ahead();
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
	if (pick.far) {
		float x = fmaxf(0, t - pick.t) / 1e6f / pick.secs;

		pick.at = x >= 1 ? 0 : pick.far * (1 - x) * (1 - x) *
			  (1 + 2 * x - pick.lean * x);
	} else {
		pick.at *= expf(-dt / .055f);
	}
	if (fabsf(pick.at) < .5f) {
		pick.at = pick.far = 0;
		pick.from = -1;
	}
	look_ahead();
	return 1;
}

/* The one or two covers in view. */
static void pick_view(struct slide *s, const struct slot *chosen)
{
	int view = in_view();
	float at = pick.at;

	s->a = chosen;
	s->b = NULL;
	if (pick.from >= 0) {
		s->b = art_get(pick.from);
	} else if (lrintf(at)) {
		int a = along(view), b = along(view + 1);

		at += view * STEP;
		s->a = a < 0 ? NULL : art_get(a);
		s->b = b < 0 || !lrintf(at) ? NULL : art_get(b);
	}
	s->u = pick.axis == 1 ? at : 0;
	s->v = pick.axis == 2 ? at : 0;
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

/* The screen's brightness, %: lower once the player is on show and left alone
 * since USED. Down slowly, and back at once as it is touched. */
static float lit(int64_t t, int64_t used)
{
	static int64_t last;
	static float down;		/* 0..1 */
	const float dt = fminf(.25f, (t - last) / 1e6f);

	last = t;
	down = t - used > conf.dim_s * 1000000 ? fminf(1, down + dt / 1.5f) : fmaxf(0, down - dt / .15f);
	return conf.brightness - fmaxf(0, conf.brightness - conf.dim) * down;
}

/* What lies at the screen's edge turns with it: gone the one way, then there the other. */
struct edge { float a; int quarter; };
static int edge_step(struct edge *e, int wanted, int quarter)	/* 1 while on its way */
{
	const float to = wanted && e->quarter == quarter;
	const float was = e->a;

	if (e->a <= 0)
		e->quarter = quarter;
	e->a = to > e->a ? fminf(1, e->a + .12f) : fmaxf(to, e->a - .2f);
	return e->a != was || (wanted && e->a < 1);
}
static struct edge bar, bolt;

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
	int hard = 0;			/* no crossfade into this game */
	int overs = 0;
	int tired = 0;			/* to be suspended once the game has stopped */
	int64_t slept_till = 0, quiet = 0;
	int dozed = 0;			/* was suspended with the lid open */
	int64_t power_at = 0;		/* the power key went down, and is still */
	int off = 0;
	int64_t used = 0;		/* when there was last a finger or a button on it */
	int64_t weighed = 0;		/* when the battery's current was last logged */
	int closed, back = 1, gyro, redraw = 1, frames = 0, late = 0;
	int64_t flipped = 0, checked = 0, cost = 0, worst = 0, began = 0, start = now_us();
	enum lid_state was;
	unsigned int read_at = 0, pad = 0, news = 0, spent = 0;
	int quarter, quarter_now;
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
	srand(now_us());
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
	draw_init(run);
	art_start();
	quarter = art_quarter();
	cores(1);		/* had it been killed in the dark */
	pthread_create(&th, NULL, watch_cores, NULL);
	music_start();
	take_library(1);
	display_open();
	rumble_start();

	lid_init(&lid, &conf.lid, closed, now_us());
	scene_init(&scene, &lid, now_us());
	scene.ready = 0;
	scene.t_game = 0;
	was = lid.state;
	if (!closed && is_music(game))
		juke_put(WHEN_DOWN);
	else if (!closed && lib.n)
		put_in_drive();
	gyro = !no_gyro && !imu_start() && !pthread_create(&th, NULL, watch_imu, NULL);
	if (verbose)
		printf("ready after %.1f s, gyro %s\n", (now_us() - start) / 1e6, gyro ? "on" : "missing");

	while (!stop) {
		struct input_event ev;
		struct lid l;
		int64_t t, seen, wait;
		int sliding = 0, missing, g, d = 0, phones;
		float buzz, loud;

		/* a touch into the frame, so the lid is read as late as may be;
		 * in the game, until the core is likely done with this one */
		t = now_us();
		wait = flipped + (scene.game >= 1 && !menu_shown() ? 9 : conf.wait_ms) * 1000;
		if (flipped && t < wait)
			usleep(wait - t);

		while (read(in[HALL].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			/* Hold while music plays, else sleep; once let go, as held on it
			 * is for turning the console off. The press that ended a sleep is
			 * seen here too, and is for neither. */
			used = now_us();
			if (ev.type == EV_KEY && ev.value == 1 && ev.code == KEY_POWER) {
				if (now_us() - slept_till < 1000000)
					dozed = tired = 0;
				else
					power_at = now_us();
			}
			if (ev.type == EV_KEY && !ev.value && ev.code == KEY_POWER && power_at) {
				power_at = 0;
				if (juke_held() != JUKE_FREE) {
					juke_ask(now_us());
				} else if (!tune.playing && due == NOT_DUE) {
					tired = 1;
				} else if (lid.state == LID_CLOSED && scene.settled) {
					menu_shut();
					pick_catch();
					pick.down = pick.axis = 0;
					pick.at = 0;
					held = both = 0;
					juke_hold(1);
					if (verbose)
						printf("locked\n");
				}
			}
			if (ev.type == EV_KEY && ev.value && juke_held() != JUKE_DARK &&
			    (ev.code == KEY_VOLUMEUP || ev.code == KEY_VOLUMEDOWN))
				for (int i = 0; i < n_params; i++)
					if (params[i].v == (audio_phones() ? &conf.phones : &conf.volume))
						conf_change(&params[i], *params[i].v +
							    (ev.code == KEY_VOLUMEUP ? 1 : -1));
			if (ev.type != EV_SW || ev.code != SW_LID)
				continue;
			pthread_mutex_lock(&lid_lock);
			lid_hall(&lid, ev.input_event_sec * 1000000LL + ev.input_event_usec,
				 ev.value);
			if (!ev.value && (asleep || now_us() - woke < 1000000))
				lid_blind(&lid, now_us());
			pthread_mutex_unlock(&lid_lock);
			redraw = 1;
			pick_catch();	/* what is seen is what is opened */
			pick.down = pick.axis = 0;
			pick.at = 0;
			menu_shut();
			juke_let_go();
			if (juke_held() != JUKE_FREE)
				juke_hold(0);
			/* Suspended while open, the switch can only wake it at its next
			 * change, the closing. Back to sleep, now until it opens. */
			if (dozed && now_us() - slept_till < 1000000) {
				tired = ev.value;
				if (tired && verbose)
					printf("only the lid closing\n");
			}
			if (!ev.value && is_music(game))
				juke_put(WHEN_DOWN);
			else if (!ev.value && lib.n)
				put_in_drive();
		}
		if (power_at && now_us() - power_at >= conf.off_ms * 1000) {
			off = stop = 1;	/* the threads' end too */
			break;
		}
		while (in[PAD].fd >= 0 && read(in[PAD].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			if (ev.type != EV_KEY)
				continue;
			used = now_us();
			for (size_t i = 0; i < sizeof(pad_map) / sizeof(pad_map[0]); i++)
				if (pad_map[i].code == ev.code)
					pad = ev.value ? pad | 1u << pad_map[i].id :
							 pad & ~(1u << pad_map[i].id);
			if (juke_held() != JUKE_FREE)
				continue;
			if (menu_shown())
				spent |= pad;	/* it may close it */
			menu_key(ev.code, ev.value, now_us());
			redraw |= menu_shown();
			if (!menu_shown() && (lid.state == LID_CLOSED ? mode != GAMES && scene.settled :
					      lid.state == LID_OPEN && is_music(game))) {
				juke_key(ev.code, ev.value, lid.state == LID_CLOSED);
				redraw = 1;
			}
			if (!ev.value)
				continue;
			/* the shoulders are in reach with the lid closed */
			if (ev.code != BTN_TL && ev.code != BTN_TR && ev.code != BTN_TL2 &&
			    ev.code != BTN_TR2 && ev.code != BTN_THUMBR) {
				pthread_mutex_lock(&lid_lock);
				lid_button(&lid, now_us());
				pthread_mutex_unlock(&lid_lock);
			}
			if (lid.state == LID_CLOSED && !scene.settled)
				continue;
			if (ev.code == BTN_THUMBR) {
				if (pick.down)
					pick_let_go(now_us(), verbose);
				menu_toggle();
				redraw = 1;
			} else if (lid.state == LID_CLOSED && !menu_shown() && mode == GAMES && (ev.code == BTN_TL || ev.code == BTN_TR))
				pick_letter(ev.code == BTN_TR ? 1 : -1);
		}
		while (in[TOUCH].fd >= 0 && read(in[TOUCH].fd, &ev, sizeof(ev)) == sizeof(ev)) {
			static int begun, ended, finger;

			used = now_us();
			if (ev.type == EV_ABS && ev.code == ABS_X)
				pick.x = ev.value;
			else if (ev.type == EV_ABS && ev.code == ABS_Y)
				pick.y = ev.value;
			else if (ev.type == EV_KEY && ev.code == BTN_TOUCH)
				*(ev.value ? &begun : &ended) = 1;
			if (ev.type == EV_SYN)
				finger = (finger || begun) && !ended;
			if (ev.type == EV_SYN && juke_held() != JUKE_FREE) {
				float u, v;

				draw_to_cover(pick.x - SIZE / 2, pick.y - SIZE / 2, &u, &v);
				if (juke_held() == JUKE_ASKS && juke_slide(u, v, begun, finger)) {
					played = now_us();
					browse_to = 0;
					if (verbose)
						printf("unlocked\n");
				}
				begun = ended = 0;
				continue;
			}
			if (ev.type == EV_SYN && menu_shown()) {
				float x = pick.x - SIZE / 2, y = pick.y - SIZE / 2, u = x, v = y;

				if (lid.state == LID_CLOSED)
					draw_to_cover(x, y, &u, &v);
				menu_touch(u, v, finger, now_us());
				begun = ended = 0;
				redraw = 1;
				continue;
			}
			if (ev.type == EV_SYN && frame.player > .9f && lid.state != LID_OPENING) {
				float x = pick.x - SIZE / 2, y = pick.y - SIZE / 2, u = x, v = y;

				if (lid.state == LID_CLOSED)
					draw_to_cover(x, y, &u, &v);
				if (juke_touch(u, v, begun, finger, &tune)) {
					begun = ended = 0;
					redraw = 1;
					continue;
				}
			}
			if (ev.type != EV_SYN || lid.state != LID_CLOSED) {
				if (ev.type == EV_SYN)
					begun = ended = 0;
				continue;
			}
			t = ev.input_event_sec * 1000000LL + ev.input_event_usec;
			if (begun)
				pick_touched(t);
			if (pick.down && !ended)
				pick_moved(t);
			if (ended && pick.down)
				pick_let_go(t, verbose);
			begun = ended = 0;
			redraw = 1;
		}
		t = now_us();
		juke_hold_step(t);
		redraw |= juke_held() == JUKE_ASKS || juke_busy();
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

		if (audio_unplugged())
			music_play(0, 20);
		music_now(&tune);
		if (verbose) {
			static struct music_now was;

			if (tune.playing != was.playing || tune.track != was.track ||
			    tune.loaded != was.loaded || tune.failed != was.failed)
				printf("music: %s%s, track %d of %d at %.1f s; ran dry %d times\n",
				       tune.failed ? "none on " : !tune.loaded ? "reading " :
				       tune.playing ? "playing " : "stopped, ",
				       tune.path, tune.track + 1, tune.tracks, tune.pos, audio_music_gaps());
			was = tune;
		}
		if (tune.playing)
			played = t;
		if (due == WHEN_DOWN && l.state == LID_CLOSED)
			due = NOT_DUE;		/* closed again before it was down */
		if (due == WHEN_DOWN && scene.prev == LID_OPEN &&
		    (scene.bare || t - scene.t_open > conf.hold_ms * 1000))
			due = WHEN_READ;
		if (tune.failed)
			due = NOT_DUE;
		music_order(lrintf(conf.shuffle) == 1, lrintf(conf.repeat) == 1,
			    lrintf(conf.repeat) == 2, lrintf(conf.shuffle) == 2);
		if (lrintf(conf.shuffle) == 2 && tune.loaded && mode != GAMES && !mix_is(mix_at)) {
			mix_make();
			look_ahead();
		}
		if (tune.over != overs && lrintf(conf.shuffle) == 2)
			mix_step(1, 0);
		overs = tune.over;
		if (due == WHEN_READ && tune.loaded) {
			music_play(1, 20);
			music_now(&tune);
			played = t;
			due = NOT_DUE;
		}
		if ((pick.down && pick.axis) || pick.at)
			browse_to = t + 8000000;
		/* what is on show is what plays, as it goes from one album to the next */
		if ((l.state == LID_CLOSED ? scene.music == 2 && player_up(t) : l.state == LID_OPEN && scene.music) &&
		    tune_at(&g, &d) && is_music(g) && (g != game || d != disc[g])) {
			game = g;
			disc[g] = d;
			look_ahead();
			redraw = 1;
		}
		if (l.state != LID_CLOSED) {
			scene.music = is_music(game);
			browse_to = 0;
		} else {
			const int up = (scene.settled || scene.prev != LID_CLOSED) && player_up(t) ? 2 : 0;

			if (up && !scene.music)		/* back from the covers */
				tune_at(&game, &d);
			if (up && !scene.music)
				disc[game] = d;
			if (up != scene.music)
				look_ahead(), redraw = 1;
			scene.music = up;
		}
		scene.playing = tune.playing;

		/* on the screen from the next refresh, its middle half of one later */
		seen = flipped + period + period / 2;
		if (seen < t)
			seen = t + period;
		missing = !lib.n || (is_music(game) ? tune.failed && due == NOT_DUE : core_failed());
		scene.ready = missing || (!is_music(game) && core_ready());
		scene_frame(&scene, &l, t, seen, &frame);
		frame.art = art_get(lib.n ? art_of(game, disc[game]) : 0);

		hurry(l.state == LID_OPENING ||
		      (l.state == LID_OPEN && frame.game < 1 && frame.player < 1) || pick.down ||
		      pick.at);
		core_run(!tired && l.state != LID_CLOSED && scene.t_game && !missing && !is_music(game));
		if (l.state == LID_OPEN && scene.t_game && !is_music(game) && tune.playing) {
			hard = conf.crossfade < .5f;
			music_play(0, fade_ms());
		}
		if (l.state == LID_CLOSED)
			hard = 0;
		if (menu_step(l.state == LID_OPEN && !missing && !is_music(game) && core_ready(),
			      l.state == LID_CLOSED, mode != GAMES, audio_phones(), t)) {
			core_restart();
			if (among_guests())	/* from its own */
				disc[game] = 0;
		}
		/* nothing is left to play in the dark: that will do as a reason too */
		if (juke_held() != JUKE_DARK || tune.playing || due != NOT_DUE)
			quiet = t;
		if (t - quiet > 30000000)
			tired = 1;
		/* where it is to be seen; elsewhere it must not cost a frame */
		if (juke_held() != JUKE_DARK && !pick.down &&
		    (menu_shown() || (l.state == LID_CLOSED && scene.settled) ||
		     (l.state == LID_OPEN && frame.player > .9f)))
			redraw |= battery_step(t);
		if (tired) {
			backlight(0);
			rumble_set(0);
			if (!core_idle()) {	/* it is saving */
				usleep(5000);
				continue;
			}
			menu_shut();
			pick_catch();
			pick.down = pick.axis = 0;
			pick.at = 0;
			conf_keep(1);
			hurry(0);
			dozed = l.state != LID_CLOSED;
			suspend(gyro, verbose);
			slept_till = quiet = now_us();
			power_at = 0;
			if (juke_held() == JUKE_DARK)
				juke_ask(slept_till);
			tired = 0;
			flipped = 0;
			redraw = 1;
			continue;
		}
		if (juke_held() != JUKE_DARK) {
			display_power(1);
			sleep_deeper(0);
		}
		if (juke_held() != JUKE_FREE || l.state == LID_OPENING || frame.player < .9f ||
		    (l.state == LID_CLOSED && !scene.music))
			used = t;
		backlight(juke_held() == JUKE_DARK ? 0 : juke_held() == JUKE_ASKS ?
			  fminf(20, conf.brightness) : lit(t, used));
		/* what was pressed in the menu is not for the game, until let go */
		spent = menu_shown() ? pad : spent & pad;
		core_pad(menu_shown() || l.state == LID_CLOSED ? 0 : pad & ~spent);
		phones = audio_phones();
		loud = phones ? conf.phones : conf.volume;
		loud = loud < 1 ? 0 : powf(10, (loud - 17) * 3 / 20);
		audio_level(l.state == LID_CLOSED ? 0 : hard && frame.game > 0 ? loud : frame.game * loud,
			    phones);
		audio_music_level(loud, phones);
		buzz = menu_buzz(t);
		rumble_set(l.state == LID_CLOSED ? buzz :
			   fmaxf(fmaxf(buzz, frame.rumble),
				 frame.game * conf.game_rumble * core_rumble()));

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

		if (l.state == LID_CLOSED && scene.settled) {
			sliding = pick_step(t);
			if (lrintf(conf.mode) != (int)mode) {
				pick_catch();
				pick.at = 0;
				take_library(0);
				redraw = 1;
			}
			if (!sliding && !pick.down)
				watch_library(t);
			if (quarter != art_quarter()) {
				quarter = art_quarter();
				art_set(arts, art_of(lib.n, 0));
				look_ahead();
			}
			if (news != art_news()) {
				news = art_news();
				redraw = 1;
			}
		}
		if (verbose && tune.playing && l.state == LID_CLOSED && t - weighed > 20000000) {
			FILE *f = fopen("/sys/class/power_supply/sc27xx-fgu/current_now", "r");
			int ua;

			if (f && fscanf(f, "%d", &ua) == 1)
				printf("playing with the screen %s, %s: %d mA\n",
				       juke_held() == JUKE_DARK ? "dark" : "on",
				       phones ? "headphones" : "speaker", ua / 1000);
			if (f)
				fclose(f);
			weighed = t;
		}
		if (juke_held() == JUKE_DARK) {
			const float left = tune.len - tune.pos;

			display_power(0);
			sleep_deeper(1);
			flipped = 0;
			/* on time for what comes after the song */
			poll(in, INPUTS, due != NOT_DUE ? 10 :
			     (!tune.playing || left > 3) && !power_at ? 1000 : 50);
			continue;
		}
		if (l.state == LID_CLOSED && frame.still && !redraw && !sliding &&
		    !menu_busy() && !buzz) {
			/* a still picture: sleep until something happens */
			flipped = 0;
			poll(in, INPUTS, 200);
			continue;
		}
		quarter_now = l.state == LID_CLOSED ? art_quarter() : 0;
		redraw = edge_step(&bar, (frame.player > .9f && l.state != LID_OPENING) ||
				   juke_held() != JUKE_FREE, quarter_now);
		redraw |= edge_step(&bolt, battery_plugged() && !menu_shown() &&
				    ((l.state == LID_CLOSED && scene.settled) ||
				     (l.state == LID_OPEN && frame.player > .9f)), quarter_now);
		target = &bufs[back];
		draw_game(!missing ? core_picture() :
			  lib.n ? message("NO DISC", "THIS ONE CANNOT BE READ") :
				  message(mode == JUKE ? "NO MUSIC YET" : "NO GAMES YET",
					  mode == JUKE ? "COPY SOME INTO THE MUSIC FOLDER" : "COPY THEM OVER BY USB"));
		if (l.state == LID_CLOSED && scene.settled && !scene.music) {
			pick_view(&slide, frame.art);
			run(slide_job);
		} else {
			run(draw_job);
		}
		if (bar.a > 0)
			juke_draw(target->px, target->stride, bar.quarter, &tune, lrintf(conf.shuffle),
				  lrintf(conf.repeat), bar.a * 256);
		if (bolt.a > 0)
			battery_corner(target->px, target->stride, bolt.quarter, bolt.a * 256);
		if (menu_shown())
			menu_draw(target->px, target->stride,
				  l.state == LID_CLOSED ? art_quarter() : 0);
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
	if (off) {
		/* dark, and felt: the key can be let go */
		backlight(0);
		rumble_set(.7f);
		usleep(150000);
	}
	conf_keep(1);
	sleep_deeper(0);
	cores(1);
	display_power(1);
	backlight(off ? 0 : conf.brightness);
	rumble_set(0);
	hurry(0);
	core_stop();
	if (gyro) {
		pthread_join(th, NULL);
		imu_stop();
	}
	if (off) {
		/* the game is saved; the rest is init's */
		printf("turning off\n");
		execl("/sbin/poweroff", "poweroff", (char *)NULL);
		perror("poweroff");
		return 1;
	}
	return 0;
}
