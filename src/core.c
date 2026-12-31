// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "audio.h"
#include "core.h"
#include "imu.h"
#include "libretro.h"
#include "music.h"

#define PANEL_HZ	60.27
#define SWAP_FRAMES	60	/* the lid's open time a game gets to see */
#define PIC_BYTES	(768 * 576 * 4)

static const char *const options[][2] = {
	{ "arq_psx_bios", "Open BIOS" },
	{ "arq_psx_fast_boot", "On" },
	{ "arq_psx_renderer", "Software" },
	{ "arq_psx_analog_start", "Off" },
};

#define CALLS(X) X(retro_set_environment) X(retro_set_video_refresh) \
	X(retro_set_audio_sample) X(retro_set_audio_sample_batch) X(retro_set_input_poll) \
	X(retro_set_input_state) X(retro_init) X(retro_deinit) X(retro_load_game) \
	X(retro_unload_game) X(retro_reset) X(retro_run) X(retro_get_system_av_info) X(retro_serialize_size) \
	X(retro_serialize) X(retro_unserialize) X(retro_get_memory_data) X(retro_get_memory_size)
#define X(f) static __typeof__(f) *p_##f;
CALLS(X)
#undef X

static pthread_t thread;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
/* under the lock */
static struct game want_game, have_game;	/* what these two point at */
static const struct game *want, *have;
static int failed;
static int want_disc, have_disc, want_run, running, restart, ticks, quit;
static struct core_stats stats;

/* the thread's own */
static char saves_dir[200];
static struct retro_disk_control_callback drive;	/* given once, not a game */
static int hidden;			/* neither picture nor sound */
static int deep;
static float aspect = 4 / 3.f;
static double fps = 60;
static uint8_t *card_seen;		/* memory card 1, as last written */
static size_t card_size;

static _Atomic unsigned int pad;
static _Atomic unsigned int motors;	/* strong << 16 | weak */

/* three pictures: one being made, one newest, one looked at */
static struct picture pics[3];
static int making = 0, looking = 2;
static _Atomic int newest = 1;		/* | 4: not looked at yet */

/* --- what the core calls --- */

static void on_log(enum retro_log_level level, const char *fmt, ...)
{
	va_list a;

	if (level < RETRO_LOG_WARN)
		return;
	va_start(a, fmt);
	vfprintf(stderr, fmt, a);
	va_end(a);
}

static bool on_rumble(unsigned port, enum retro_rumble_effect which, uint16_t strength)
{
	unsigned int m = atomic_load(&motors);

	if (port)
		return true;
	atomic_store(&motors, which == RETRO_RUMBLE_STRONG ?
		     (m & 0xffff) | (unsigned int)strength << 16 : (m & 0xffff0000) | strength);
	return true;
}

static void take_av(const struct retro_system_av_info *av)
{
	aspect = av->geometry.aspect_ratio > 0 ? av->geometry.aspect_ratio : 4 / 3.f;
	fps = av->timing.fps;
	/* near the screen's rate it runs in step with the screen */
	audio_rate(av->timing.sample_rate * (fabs(fps / PANEL_HZ - 1) < .015 ? PANEL_HZ / fps : 1));
}

static bool on_env(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		deep = *(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_XRGB8888;
		return deep || *(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = saves_dir;
		return true;
	case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
		drive = *(struct retro_disk_control_callback *)data;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = on_log;
		return true;
	case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
		((struct retro_rumble_interface *)data)->set_rumble_state = on_rumble;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
		*(bool *)data = false;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *v = data;

		v->value = NULL;
		for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); i++)
			if (!strcmp(v->key, options[i][0]))
				v->value = options[i][1];
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_SET_GEOMETRY: {
		float a = ((struct retro_game_geometry *)data)->aspect_ratio;

		aspect = a > 0 ? a : 4 / 3.f;
		return true;
	}
	case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
		take_av(data);
		return true;
	}
	return false;
}

static void on_video(const void *data, unsigned w, unsigned h, size_t pitch)
{
	static unsigned int serial;
	struct picture *p = &pics[making];

	if (!data || hidden || pitch * h > PIC_BYTES)
		return;
	memcpy(p->px, data, pitch * h);
	p->w = w;
	p->h = h;
	p->pitch = pitch;
	p->deep = deep;
	p->aspect = aspect;
	p->serial = ++serial;
	making = atomic_exchange(&newest, making | 4) & 3;
}

static int16_t sound[4096 * 2];
static int sound_n;

static size_t on_sound(const int16_t *lr, size_t n)
{
	if (!hidden)
		for (size_t i = 0; i < n && sound_n < 4096; i++, sound_n++) {
			sound[sound_n * 2] = lr[i * 2];
			sound[sound_n * 2 + 1] = lr[i * 2 + 1];
		}
	return n;
}

static void on_sample(int16_t l, int16_t r)
{
	int16_t s[2] = { l, r };

	on_sound(s, 1);
}

static void on_poll(void) { }

static int16_t on_input(unsigned port, unsigned device, unsigned index, unsigned id)
{
	unsigned int b = atomic_load(&pad);

	(void)index;
	if (port || device != RETRO_DEVICE_JOYPAD || hidden)
		return 0;
	return id == RETRO_DEVICE_ID_JOYPAD_MASK ? b : b >> id & 1;
}

/* --- saves --- */

static const char *file_of(const struct game *g, const char *ext)
{
	static char path[400];

	snprintf(path, sizeof(path), "%s/%s.%s", saves_dir, g->name, ext);
	return path;
}

/* All of it on the disk under its name, or the old file as it was. */
static int write_file(const char *path, const void *a, size_t na, const void *b, size_t nb)
{
	char tmp[410];
	int fd, ok;

	snprintf(tmp, sizeof(tmp), "%s.new", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	ok = fd >= 0;
	for (int i = 0; ok && i < 2; i++) {
		const uint8_t *p = i ? b : a;
		size_t n = i ? nb : na;

		while (n > 0) {
			ssize_t r = write(fd, p, n);

			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0) {
				ok = 0;
				break;
			}
			p += r;
			n -= r;
		}
	}
	ok = ok && !fsync(fd);
	if (fd >= 0)
		ok = !close(fd) && ok;
	ok = ok && !rename(tmp, path);
	if (!ok) {
		perror(path);
		unlink(tmp);
	}
	return ok ? 0 : -1;
}

static void *read_file(const char *path, size_t *n)
{
	struct stat st;
	uint8_t *b = NULL;
	size_t got = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd >= 0 && !fstat(fd, &st) && st.st_size > 0 && (b = malloc(st.st_size)))
		while (got < (size_t)st.st_size) {
			ssize_t r = read(fd, b + got, st.st_size - got);

			if (r <= 0)
				break;
			got += r;
		}
	if (fd >= 0)
		close(fd);
	*n = got;
	return b;
}

/* A state file's start; then the state, and the path of the disc if it was a guest. */
struct head { char magic[8]; uint32_t disc, size; };
#define MAGIC "SPINDL1"

static void save_card(void)
{
	void *card = p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);

	if (!card || !card_size || !memcmp(card, card_seen, card_size))
		return;
	if (!write_file(file_of(have, "srm"), card, card_size, NULL, 0))
		memcpy(card_seen, card, card_size);
}

static void save_all(void)
{
	struct head h = { MAGIC, have_disc, p_retro_serialize_size() };
	const char *guest = have->guest && have_disc == have->discs - 1 ? have->disc[have_disc].path : "";
	char *b = malloc(h.size + PATH_LEN);

	save_card();
	if (b && p_retro_serialize(b, h.size)) {
		memcpy(b + h.size, guest, strlen(guest));
		write_file(file_of(have, "state"), &h, sizeof(h), b, h.size + strlen(guest));
	}
	else {
		fprintf(stderr, "core: no state of %s\n", have->name);
	}
	free(b);
}

int core_last_disc(const struct game *g, int64_t *when, char *guest)
{
	struct head h = { 0 };
	struct stat st;
	int fd = open(file_of(g, "state"), O_RDONLY | O_CLOEXEC), ok, n;

	if (fd < 0)
		return -1;
	ok = read(fd, &h, sizeof(h)) == sizeof(h) && !strcmp(h.magic, MAGIC) && !fstat(fd, &st);
	*guest = 0;
	n = ok ? pread(fd, guest, PATH_LEN - 1, sizeof(h) + (off_t)h.size) : 0;
	guest[n > 0 ? n : 0] = 0;
	close(fd);
	if (*guest)
		h.disc = g->discs;
	else
		ok = ok && (int)h.disc < g->discs;
	if (ok && when)
		*when = st.st_mtime;
	return ok ? (int)h.disc : -1;
}

/* --- games and discs --- */

static void unload(void)
{
	if (!have)
		return;
	save_all();
	p_retro_unload_game();
	atomic_store(&motors, 0);
	free(card_seen);
	card_seen = NULL;
	card_size = 0;
}

/* The core takes discs only from a playlist, and changes them only with the
 * tray open. */
static int put_in(int disc, int frames)
{
	if (!drive.set_eject_state || !drive.set_eject_state(true) || !drive.set_image_index(disc)) {
		fprintf(stderr, "core: disc %d will not go in\n", disc + 1);
		if (drive.set_eject_state)
			drive.set_eject_state(false);
		return -1;
	}
	hidden = 1;
	for (int i = 0; i < frames; i++)
		p_retro_run();
	hidden = 0;
	return drive.set_eject_state(false) ? 0 : -1;
}

/* Start from the disc in the drive. */
static void reset(void)
{
	p_retro_reset();
	atomic_store(&motors, 0);
}

/* The image of a disc; of an album, a sheet that makes a CD of it. */
static int image_of(const struct game *g, int i, char *path)
{
	if (!g->disc[i].album) {
		snprintf(path, PATH_LEN, "%s", g->disc[i].path);
		return 0;
	}
	snprintf(path, PATH_LEN, "%s", file_of(g, "cue"));
	return music_cue(g->disc[i].path, path) ? 0 : -1;
}

/* What is in the state file B, if anything: the disc that was in the drive, or -1 if that
 * is not one of G's as it is now. */
static int saved(const struct game *g, const uint8_t *b, size_t n, struct head *h, int *disc)
{
	const int own = g->discs - g->guest;
	size_t rest;

	if (!b || n <= sizeof(*h))
		return 0;
	memcpy(h, b, sizeof(*h));
	if (strcmp(h->magic, MAGIC) || h->size > n - sizeof(*h))
		return 0;
	rest = n - sizeof(*h) - h->size;
	*disc = h->disc;
	if (rest)
		*disc = g->guest && rest == strlen(g->disc[own].path) &&
			!memcmp(b + n - rest, g->disc[own].path, rest) ? own : -1;
	return *disc < own || rest;
}

/* "disc" is the one asked for, then the one that is in, or -1 if the game has yet to
 * notice that it is another. */
static int load(const struct game *g, int *disc, int *is_fresh)
{
	struct retro_game_info info = { .path = g->disc[0].path };
	struct retro_system_av_info av;
	struct head h;
	uint8_t *b;
	size_t n;
	void *card;
	int was;

	if (g->discs > 1) {
		char list[MAX_DISCS * (PATH_LEN + 1)] = "";

		for (int i = 0; i < g->discs; i++) {
			char path[PATH_LEN];

			if (image_of(g, i, path))
				return -1;
			strcat(list, path);
			strcat(list, "\n");
		}
		info.path = file_of(g, "m3u");
		if (write_file(info.path, list, strlen(list), NULL, 0))
			return -1;
	}
	if (!p_retro_load_game(&info))
		return -1;
	p_retro_get_system_av_info(&av);
	take_av(&av);

	card = p_retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
	card_size = card ? p_retro_get_memory_size(RETRO_MEMORY_SAVE_RAM) : 0;
	b = read_file(file_of(g, "srm"), &n);
	if (b && n == card_size)
		memcpy(card, b, n);
	free(b);
	card_seen = malloc(card_size + 1);
	if (card_seen)
		memcpy(card_seen, card, card_size);
	else
		card_size = 0;

	*is_fresh = 1;
	b = read_file(file_of(g, "state"), &n);
	if (saved(g, b, n, &h, &was)) {
		/* its disc first: the state does not bring it */
		if ((was <= 0 || !put_in(was, 0)) && p_retro_unserialize(b + sizeof(h), h.size)) {
			*is_fresh = 0;
			*disc = was;
		}
		if (*is_fresh)
			fprintf(stderr, "core: the state of %s does not load; starting it\n", g->name);
	}
	free(b);
	if (*is_fresh && g->guest && *disc == g->discs - 1)
		*disc = 0;		/* it cannot start from that */
	if (*is_fresh && g->discs > 1) {
		/* the core always loads the first one: boot from ours instead */
		if (put_in(*disc, 0))
			*disc = 0;
		reset();
	}
	return 0;
}

/* --- the thread --- */

static void one_frame(void)
{
	int64_t t = now_us();
	float ms;

	sound_n = 0;
	p_retro_run();
	ms = (now_us() - t) / 1e3f;
	audio_write(sound, sound_n);

	pthread_mutex_lock(&lock);
	stats.frames++;
	stats.ms += ms;
	stats.slow += ms > 16.6f;
	stats.worst = fmaxf(stats.worst, ms);
	stats.gaps += audio_gaps();
	pthread_mutex_unlock(&lock);
}

static int same(const struct game *a, const struct game *b)
{
	if (!a || !b || strcmp(a->name, b->name) || a->discs != b->discs)
		return 0;
	for (int i = 0; i < a->discs; i++)
		if (strcmp(a->disc[i].path, b->disc[i].path))
			return 0;
	return 1;
}

static void *work(void *arg)
{
	static struct game next;
	int since_card = 0;
	cpu_set_t big;

	(void)arg;
	CPU_ZERO(&big);
	CPU_SET(6, &big);
	CPU_SET(7, &big);
	sched_setaffinity(0, sizeof(big), &big);
	p_retro_init();
	audio_open();

	pthread_mutex_lock(&lock);
	while (!quit) {
		int disc = want_disc, run = want_run;

		if (want && (!same(want, have) || disc != have_disc)) {
			const struct game *g = &next;
			int other = !same(want, have);
			int now_disc = have_disc, is_fresh = 0, ok = 1;
			int64_t t = now_us();

			next = *want;
			pthread_mutex_unlock(&lock);
			if (running)
				audio_pause();
			running = 0;
			if (other) {
				unload();
				now_disc = disc;
				ok = !load(g, &now_disc, &is_fresh);
			}
			if (ok && now_disc != disc && !(is_fresh && g->guest) && !put_in(disc, SWAP_FRAMES))
				now_disc = disc;
			fprintf(stderr, "core: %s, disc %d, %s, in %.0f ms\n", g->name, now_disc + 1,
				!ok ? "failed" : is_fresh ? "started" : "resumed",
				(now_us() - t) / 1e3);
			pthread_mutex_lock(&lock);
			have_game = next;
			have = ok ? &have_game : NULL;
			have_disc = now_disc;
			ticks = 0;
			if (same(want, g) && want_disc == disc && (!ok || now_disc != disc)) {
				/* no use in trying again: stay with what there is */
				failed = !ok;
				want = ok ? want : NULL;
				want_disc = have_disc;
			}
			continue;
		}
		if (have && restart) {
			const int guest = have->guest && have_disc == have->discs - 1;

			restart = 0;
			pthread_mutex_unlock(&lock);
			if (guest && !put_in(0, 0)) {	/* it does not start from that */
				pthread_mutex_lock(&lock);
				if (want_disc == have_disc)
					want_disc = 0;
				have_disc = 0;
				pthread_mutex_unlock(&lock);
			}
			reset();
			fprintf(stderr, "core: %s restarted from disc %d\n", have->name, have_disc + 1);
			pthread_mutex_lock(&lock);
			continue;
		}
		if (!have || !run) {
			if (running) {
				pthread_mutex_unlock(&lock);
				audio_pause();
				atomic_store(&motors, 0);
				save_all();
				running = 0;
				pthread_mutex_lock(&lock);
				continue;	/* things may have changed */
			}
			pthread_cond_wait(&changed, &lock);
			continue;
		}
		if (!running) {
			/* they may have been away, and that is forgotten then */
			sched_setaffinity(0, sizeof(big), &big);
			running = 1;
			ticks = 0;
		}
		if (fabs(fps / PANEL_HZ - 1) < .015) {
			if (!ticks) {
				pthread_cond_wait(&changed, &lock);
				continue;
			}
			ticks--;
			pthread_mutex_unlock(&lock);
			one_frame();
		} else {	/* PAL: by the sound */
			pthread_mutex_unlock(&lock);
			if (audio_hungry())
				one_frame();
			else
				usleep(1000);
		}
		if (++since_card >= 60) {
			since_card = 0;
			save_card();
		}
		pthread_mutex_lock(&lock);
	}
	pthread_mutex_unlock(&lock);
	if (running)
		audio_pause();
	unload();
	p_retro_deinit();
	return NULL;
}

int core_start(const char *so, const char *saves)
{
	void *lib = dlopen(so, RTLD_NOW);

	snprintf(saves_dir, sizeof(saves_dir), "%s", saves);
	mkdir(saves, 0755);
	if (!lib) {
		fprintf(stderr, "core: %s\n", dlerror());
		return -1;
	}
#define X(f) if (!(p_##f = (__typeof__(f) *)dlsym(lib, #f))) return -1;
	CALLS(X)
#undef X
	for (int i = 0; i < 3; i++)
		if (!(pics[i].px = calloc(1, PIC_BYTES)))
			return -1;
	p_retro_set_environment(on_env);
	p_retro_set_video_refresh(on_video);
	p_retro_set_audio_sample(on_sample);
	p_retro_set_audio_sample_batch(on_sound);
	p_retro_set_input_poll(on_poll);
	p_retro_set_input_state(on_input);
	return pthread_create(&thread, NULL, work, NULL) ? -1 : 0;
}

void core_stop(void)
{
	pthread_mutex_lock(&lock);
	quit = 1;
	pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
	pthread_join(thread, NULL);
}

void core_want(const struct game *g, int disc)
{
	pthread_mutex_lock(&lock);
	want_game = *g;
	want = &want_game;
	want_disc = disc;
	failed = 0;
	pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
}

int core_ready(void)
{
	int r;

	pthread_mutex_lock(&lock);
	r = have && same(have, want) && have_disc == want_disc;
	pthread_mutex_unlock(&lock);
	return r;
}

int core_failed(void)
{
	int r;

	pthread_mutex_lock(&lock);
	r = failed;
	pthread_mutex_unlock(&lock);
	return r;
}

void core_run(int on)
{
	pthread_mutex_lock(&lock);
	if (want_run != on) {
		want_run = on;
		pthread_cond_signal(&changed);
	}
	pthread_mutex_unlock(&lock);
}

int core_idle(void)
{
	int r;

	pthread_mutex_lock(&lock);
	r = !running;
	pthread_mutex_unlock(&lock);
	return r;
}

void core_restart(void)
{
	pthread_mutex_lock(&lock);
	restart = 1;
	pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
}

void core_tick(int n)
{
	pthread_mutex_lock(&lock);
	ticks += n;
	if (ticks > 3) {
		if (running)
			stats.late += ticks - 3;
		ticks = 3;
	}
	pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
}

void core_pad(unsigned int buttons)
{
	atomic_store(&pad, buttons);
}

const struct picture *core_picture(void)
{
	if (atomic_load(&newest) & 4)
		looking = atomic_exchange(&newest, looking) & 3;
	return &pics[looking];
}

float core_rumble(void)
{
	unsigned int m = atomic_load(&motors);

	/* the small motor is a buzz next to the big one */
	return fmaxf((m >> 16) / 65535.f, (m & 0xffff) / 65535.f * .4f);
}

void core_stats(struct core_stats *s)
{
	pthread_mutex_lock(&lock);
	*s = stats;
	stats = (struct core_stats){ 0 };
	pthread_mutex_unlock(&lock);
}
