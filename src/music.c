// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libchdr/chd.h>

#include "audio.h"
#include "music.h"
#include "song.h"
#include "tag.h"

#define SECTOR		588		/* frames of sound; 75 a second */
#define SHORTEST	(20 * 75)
#define RING		(1 << 17)	/* frames: 3 s ahead */
#define SOFT		240		/* frames, so that a jump does not click */
#define MOST		600
#define MARKS		128

struct track {
	long first, sectors;	/* where in its file */
	int file;		/* a .cue's */
	int swapped;		/* high byte first */
	int listed;		/* its place before any were left out */
	int order;		/* of a song, by its tag */
};
struct disc_tracks {
	int n, files, songs;
	struct track t[MOST];
	char file[MOST][PATH_LEN];
};

/* --- what is on a disc, without decoding any of it --- */

static uint64_t big(const uint8_t *p, int n)
{
	uint64_t v = 0;

	while (n--)
		v = v << 8 | *p++;
	return v;
}

/* A .chd lists its tracks in a chain of notes. */
static int list_chd(const char *path, struct disc_tracks *d)
{
	uint8_t h[64], e[16];
	uint64_t at;
	long first = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	if (pread(fd, h, sizeof(h), 0) != sizeof(h) || memcmp(h, "MComprHD", 8)) {
		close(fd);
		return -1;
	}
	at = big(h + (big(h + 12, 4) >= 5 ? 48 : 36), 8);
	for (int i = 0; at && i < 300 && pread(fd, e, 16, at) == 16; i++) {
		char s[256] = "", type[32] = "", pre_type[32] = "";
		int size = big(e + 5, 3), number, sectors = 0, pre = 0;
		int is_new = !memcmp(e, "CHT2", 4);

		if ((is_new || !memcmp(e, "CHTR", 4)) && size < (int)sizeof(s) &&
		    pread(fd, s, size, at + 16) == size &&
		    sscanf(s, "TRACK:%d TYPE:%31s SUBTYPE:%*s FRAMES:%d PREGAP:%d PGTYPE:%31s",
			   &number, type, &sectors, &pre, pre_type) >= 3) {
			/* a pregap that is in the image is part of the count */
			int skip = *pre_type == 'V' && pre < sectors ? pre : 0;

			if (!strcmp(type, "AUDIO") && d->n < MOST)
				d->t[d->n++] = (struct track){ first + skip, sectors - skip, 0, 1, 0, 0 };
			first += (sectors + 3) / 4 * 4;
		}
		at = big(e + 8, 8);
	}
	close(fd);
	return 0;
}

static int list_cue(const char *path, struct disc_tracks *d)
{
	FILE *f = fopen(path, "r");
	char line[600];
	int file = -1, audio = 0, swapped = 0, known = 0, open_track = -1;
	long size = 0;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		char *p = line + strspn(line, " \t\xef\xbb\xbf"), *q;
		int m, s, k, index;

		if (!strncasecmp(p, "FILE", 4) && file + 1 < MOST) {
			const char *slash = strrchr(path, '/');
			char name[PATH_LEN] = "";
			struct stat st;

			if (open_track >= 0)
				d->t[open_track].sectors = size - d->t[open_track].first;
			open_track = -1;
			if (sscanf(p + 4, " \"%399[^\"]\"", name) != 1)
				sscanf(p + 4, " %399s", name);
			q = strrchr(p, '"');
			q = strcasestr(q ? q : p, "MOTOROLA");
			swapped = !!q;
			known = q || strcasestr(p, "BINARY");
			file++;
			d->files = file + 1;
			if (snprintf(d->file[file], PATH_LEN, "%.*s%s", slash ? (int)(slash - path) + 1 : 0,
				     path, name) >= PATH_LEN)
				known = 0;
			size = stat(d->file[file], &st) ? 0 : st.st_size / 2352;
		} else if (!strncasecmp(p, "TRACK", 5)) {
			audio = known && strcasestr(p, "AUDIO");
		} else if (sscanf(p, "INDEX %d %d:%d:%d", &index, &m, &s, &k) == 4) {
			long at = (m * 60L + s) * 75 + k;

			/* the one before ends where this one's gap begins */
			if (open_track >= 0)
				d->t[open_track].sectors = at - d->t[open_track].first;
			open_track = -1;
			if (audio && index == 1 && d->n < MOST) {
				open_track = d->n++;
				d->t[open_track] = (struct track){ at, 0, file, swapped, 0, 0 };
			}
		}
	}
	if (open_track >= 0)
		d->t[open_track].sectors = size - d->t[open_track].first;
	fclose(f);
	return 0;
}

static pthread_mutex_t listing = PTHREAD_MUTEX_INITIALIZER;	/* for this: */
static const struct disc_tracks *sorting;
static int by_order(const void *a, const void *b)
{
	const struct track *x = a, *y = b;

	return x->order != y->order ? (x->order > y->order) - (x->order < y->order) :
	       strcasecmp(sorting->file[x->file], sorting->file[y->file]);
}

/* The songs in a folder, or in several with line ends between. */
static int list_songs(const char *path, struct disc_tracks *d)
{
	char folders[PATH_LEN], *rest, *folder;

	snprintf(folders, sizeof(folders), "%s", path);
	for (folder = strtok_r(folders, "\n", &rest); folder; folder = strtok_r(NULL, "\n", &rest)) {
		struct dirent *e;
		DIR *in = opendir(folder);

		while (in && (e = readdir(in)) && d->n < MOST) {
			struct tag t;

			if (!is_song(e->d_name) || snprintf(d->file[d->n], PATH_LEN, "%s/%s", folder,
							    e->d_name) >= PATH_LEN)
				continue;
			tag_read(d->file[d->n], &t);
			d->t[d->n] = (struct track){ .file = d->n, .sectors = SHORTEST,
				.order = t.disc * 10000 + (t.track ? t.track : 9999) };
			d->n++;
		}
		if (in)
			closedir(in);
	}
	d->files = d->n;
	d->songs = 1;
	sorting = d;
	qsort(d->t, d->n, sizeof(d->t[0]), by_order);
	return 0;
}

static int list(const char *path, struct disc_tracks *d)
{
	struct stat st;

	const char *dot = strrchr(path, '.');
	int n = 0, r = -1;

	d->n = d->files = d->songs = 0;
	if (strchr(path, '\n') || (!stat(path, &st) && S_ISDIR(st.st_mode)))
		r = list_songs(path, d);
	else if (dot && !strcasecmp(dot, ".chd"))
		r = list_chd(path, d);
	else if (dot && !strcasecmp(dot, ".cue"))
		r = list_cue(path, d);
	for (int i = 0; i < d->n; i++)
		if (d->t[i].sectors >= SHORTEST)
			d->t[n++] = d->t[i];
	d->n = n;
	for (int i = 0; i < n; i++)
		d->t[i].listed = i;
	return r;
}

int music_tunes(const char *path)
{
	static struct disc_tracks d;	/* the main thread's */
	int n;

	pthread_mutex_lock(&listing);
	n = list(path, &d) ? 0 : d.n;
	pthread_mutex_unlock(&listing);
	return n;
}

int music_cue(const char *path, const char *to)
{
	static struct disc_tracks d;	/* the core's thread's */
	const float room = 79.5f * 60;
	float len = 0;
	int n = 0;
	FILE *f;

	pthread_mutex_lock(&listing);
	if (list(path, &d))
		d.n = 0;
	pthread_mutex_unlock(&listing);
	f = d.n && d.songs ? fopen(to, "w") : NULL;
	for (int i = 0; f && i < d.n && n < 99; i++) {
		const char *song = d.file[d.t[i].file], *dot = strrchr(song, '.');
		const float secs = song_on_cd(song);

		if (secs < 4 || strchr(song, '"') || len + secs + 2 > room) {
			fprintf(stderr, "music: %s is not on the CD: %s\n", song, secs < 4 ?
				"not 44.1 kHz" : "no room");
			continue;
		}
		len += secs;
		fprintf(f, "FILE \"%s\" %s\n  TRACK %02d AUDIO\n    INDEX 01 00:00:00\n", song,
			strcasecmp(dot, ".wav") ? "MP3" : "WAVE", ++n);
	}
	if (f && fclose(f))
		n = 0;
	return n;
}

/* --- reading it, on the reader's thread --- */

static struct disc_tracks disc;
static chd_file *chd;
static uint8_t *hunk;
static int hunk_size;
static long hunk_at;
static int bin = -1, bin_file;

static void shut(void)
{
	if (chd)
		chd_close(chd);
	chd = NULL;
	free(hunk);
	hunk = NULL;
	if (bin >= 0)
		close(bin);
	bin = -1;
	song_close();
}

static int reach(const char *path)
{
	const chd_header *h;
	int r;

	shut();
	pthread_mutex_lock(&listing);
	r = list(path, &disc);
	pthread_mutex_unlock(&listing);
	if (r || !disc.n)
		return -1;
	if (disc.files)
		return 0;
	if (chd_open(path, CHD_OPEN_READ, NULL, &chd) != CHDERR_NONE) {
		chd = NULL;
		return -1;
	}
	h = chd_get_header(chd);
	hunk_size = h->hunkbytes;
	hunk_at = -1;
	hunk = malloc(hunk_size);
	return hunk && hunk_size >= 2448 ? 0 : -1;
}

/* One sector of a track; silence if it cannot be read. */
static void sector(const struct track *t, long k, int16_t *lr)
{
	const uint8_t *p = NULL;
	uint8_t raw[SECTOR * 4];

	k += t->first;
	if (chd) {
		int each = hunk_size / 2448;

		if (k / each != hunk_at) {
			hunk_at = k / each;
			if (chd_read(chd, hunk_at, hunk) != CHDERR_NONE)
				hunk_at = -1;
		}
		if (hunk_at >= 0)
			p = hunk + k % each * 2448;
	} else {
		if (bin < 0 || bin_file != t->file) {
			if (bin >= 0)
				close(bin);
			bin = open(disc.file[bin_file = t->file], O_RDONLY | O_CLOEXEC);
		}
		if (bin >= 0 && pread(bin, raw, sizeof(raw), k * 2352) == sizeof(raw))
			p = raw;
	}
	for (int i = 0; i < SECTOR * 2; i++)
		lr[i] = !p ? 0 : t->swapped ? p[i * 2] << 8 | p[i * 2 + 1] :
			p[i * 2 + 1] << 8 | p[i * 2];
}

/* Whether there is anything to hear: a look at twelve places. */
static int heard(const struct track *t)
{
	int16_t lr[SECTOR * 2];

	for (int i = 0; i < 12; i++) {
		sector(t, t->sectors * (2 * i + 1) / 24, lr);
		for (int k = 0; k < SECTOR * 2; k++)
			if (abs(lr[k]) > 103)	/* -50 dB */
				return 1;
	}
	return 0;
}

/* --- the ring between that thread and the sound --- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;	/* for the reader */
static pthread_cond_t wanted = PTHREAD_COND_INITIALIZER;	/* for the feeder */
/* all of it under the lock */
static int16_t ring[RING][2];
static uint64_t put, got;		/* frames, ever */
static struct { uint64_t at; int track; long from; } mark[MARKS];	/* what they were of */
static unsigned int marks;
static struct music_now now;
static char want_path[PATH_LEN];
static int want_load, playing, ended;
static int held;			/* a new disc: not into the old one's fade */
static uint64_t held_at;		/* from here on */
static int want_track = -1;		/* a jump, or -1 */
static long want_from;			/* frames into it */
static long length[MOST];		/* frames; of a song only once it was opened */
static int order[MOST];			/* the tracks as they are to be played */
static int shuffle, repeat_one, repeat_all, alone;
static int want_listed;
static int reading;			/* the track that goes into the ring now */

static void add_mark(int track, long from)
{
	mark[marks % MARKS].at = put;
	mark[marks % MARKS].track = track;
	mark[marks++ % MARKS].from = from;
}

/* Where the sound is, in frames. */
static long place(int *track)
{
	for (unsigned int i = marks; i-- && marks - i <= MARKS; )
		if (mark[i % MARKS].at <= got + SOFT) {	/* past the end of what was dropped */
			*track = mark[i % MARKS].track;
			return mark[i % MARKS].from + (got > mark[i % MARKS].at ? got - mark[i % MARKS].at : 0);
		}
	*track = 0;
	return 0;
}

/* Puts the tracks in order, FIRST at the front if they are shuffled; -1: any. */
static void arrange(int first)
{
	const int n = now.tracks;

	for (int i = 0; i < n; i++)
		order[i] = i;
	if (!shuffle)
		return;
	for (int i = n - 1; i > 0; i--) {
		int k = rand() % (i + 1), was = order[i];

		order[i] = order[k];
		order[k] = was;
	}
	for (int i = 0; i < n; i++)
		if (order[i] == first) {
			order[i] = order[0];
			order[0] = first;
		}
}

static int turn_of(int track)
{
	for (int i = 0; i < now.tracks; i++)
		if (order[i] == track)
			return i;
	return 0;
}

/* The one after TRACK when that ends, or -1. SILENT: there was nothing in it. */
static int after(int track, int silent)
{
	int i = turn_of(track) + 1;

	if (repeat_one && !silent)
		return track;
	if (alone)
		return -1;
	if (i < now.tracks)
		return order[i];
	if (!repeat_all)
		return -1;
	if (shuffle && now.tracks > 1) {	/* anew, and not the same one twice */
		arrange(-1);
		if (order[0] == track) {
			order[0] = order[now.tracks - 1];
			order[now.tracks - 1] = track;
		}
	}
	return order[0];
}

/* Drops what waits, but for a few frames that end it softly. */
static void flush(void)
{
	int left = put - got < SOFT ? put - got : SOFT;

	for (int i = 0; i < left; i++)
		for (int c = 0; c < 2; c++)
			ring[(got + i) % RING][c] = ring[(got + i) % RING][c] * (left - i) / left;
	put = got + left;
	ended = 0;
}

int music_read(int16_t *lr, int frames)
{
	uint64_t end;
	int n;

	pthread_mutex_lock(&lock);
	end = held ? held_at : put;
	n = end - got < (uint64_t)frames ? end - got : (uint64_t)frames;
	for (int i = 0; i < n; i++) {
		lr[i * 2] = ring[(got + i) % RING][0];
		lr[i * 2 + 1] = ring[(got + i) % RING][1];
	}
	got += n;
	if (!n && ended && !held) {	/* the disc is over: back to its start */
		playing = ended = 0;
		now.over++;
		want_track = order[0];
		want_from = 0;
		n = -1;
	}
	/* in one go, not a little each time: that lets the processor sleep */
	if (put - got < RING / 2 || want_track >= 0)
		pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
	return n;
}

/* The next frames of the track being read, AT frames into it; fewer at its end. */
static int read_on(const struct track *t, long at, int16_t *lr, int frames)
{
	int n = 0;

	if (disc.songs)
		return song_read(lr, frames);
	for (; n + SECTOR <= frames && at / SECTOR < t->sectors; n += SECTOR, at += SECTOR)
		sector(t, at / SECTOR, lr + n * 2);
	return n;
}

static void *reader(void *arg)
{
	static int16_t lr[8 * SECTOR][2];
	int fresh = 0;		/* it does not follow on what was read before */
	int begin = 0;		/* a track is to be started, AT frames into it */
	int empty = 0;		/* tracks in a row with nothing in them */
	long at = 0;

	(void)arg;
	pthread_mutex_lock(&lock);
	for (;;) {
		if (want_load) {
			char path[PATH_LEN];
			int ok, n = 0, listed, over = now.over;

			want_load = 0;
			want_track = -1;
			listed = want_listed;
			memcpy(path, want_path, sizeof(path));
			memset(&now, 0, sizeof(now));
			now.over = over;
			memcpy(now.path, path, sizeof(path));
			pthread_mutex_unlock(&lock);
			ok = *path && !reach(path);
			if (!*path)
				shut();
			for (int i = 0; ok && i < disc.n; i++)
				if (disc.songs || heard(&disc.t[i]))
					disc.t[n++] = disc.t[i];
			pthread_mutex_lock(&lock);
			if (want_load)
				continue;
			flush();
			held = 1;
			held_at = put;
			disc.n = now.tracks = n;
			for (int i = 0; i < n; i++)
				length[i] = disc.songs ? 0 : disc.t[i].sectors * SECTOR;
			now.loaded = n > 0;
			now.failed = !n && *path;
			reading = 0;
			while (listed > 0 && reading + 1 < n && disc.t[reading].listed < listed)
				reading++;
			arrange(listed < 0 ? -1 : reading);
			if (listed < 0 && n)
				reading = order[0];
			at = empty = 0;
			fresh = begin = 1;
			add_mark(reading, 0);
			continue;
		}
		if (now.loaded && want_track >= 0) {
			flush();
			reading = want_track;
			at = want_from / SECTOR * SECTOR;
			want_track = -1;
			empty = 0;
			fresh = begin = 1;
			add_mark(reading, at);
			continue;
		}
		if (now.loaded && !ended && put - got < RING - 8 * SECTOR) {
			const struct track *t = &disc.t[reading];
			long all = -1;
			int n, next;

			pthread_mutex_unlock(&lock);
			if (begin && disc.songs) {
				all = song_open(disc.file[t->file]) ? 0 : song_frames();
				song_seek(at);
			}
			n = read_on(t, at, lr[0], 8 * SECTOR);
			for (int i = 0; fresh && i < SOFT && i < n; i++)
				for (int c = 0; c < 2; c++)
					lr[i][c] = lr[i][c] * i / SOFT;
			pthread_mutex_lock(&lock);
			if (all >= 0 && !want_load)
				length[reading] = all;
			if (want_load || want_track >= 0)
				continue;
			empty = n || !begin ? 0 : empty + 1;
			fresh = begin = 0;
			for (int i = 0; i < n; i++)
				memcpy(ring[(put + i) % RING], lr[i], 4);
			put += n;
			at += n;
			if (n == 8 * SECTOR)
				continue;
			next = empty > now.tracks ? -1 : after(reading, empty > 0);
			if (next < 0) {
				ended = 1;
			} else {
				reading = next;
				at = 0;
				begin = 1;
				add_mark(reading, 0);
			}
			continue;
		}
		pthread_cond_wait(&changed, &lock);
	}
	return NULL;
}

/* Keeps the sound going while no game does. */
static void *feeder(void *arg)
{
	(void)arg;
	for (;;) {
		int ms = audio_feed();

		usleep(ms ? ms * 1000 : 5000);
		if (ms)
			continue;
		pthread_mutex_lock(&lock);
		while (!playing)
			pthread_cond_wait(&wanted, &lock);
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

/* --- from the main thread --- */

void music_start(void)
{
	struct sched_param rt = { .sched_priority = 10 };
	pthread_mutexattr_t a;
	pthread_t th;

	/* whoever holds it runs as if it were the sound's thread */
	pthread_mutexattr_init(&a);
	pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
	pthread_mutex_init(&lock, &a);
	pthread_create(&th, NULL, reader, NULL);
	pthread_create(&th, NULL, feeder, NULL);
	pthread_setschedparam(th, SCHED_FIFO, &rt);
}

void music_load(const char *path, int fade_ms, int listed)
{
	pthread_mutex_lock(&lock);
	want_listed = listed;
	snprintf(want_path, sizeof(want_path), "%s", path);
	want_load = 1;
	playing = 0;
	now.loaded = now.failed = 0;
	snprintf(now.path, sizeof(now.path), "%s", path);
	pthread_cond_signal(&changed);
	pthread_mutex_unlock(&lock);
	audio_music(0, fade_ms);
}

void music_play(int on, int fade_ms)
{
	pthread_mutex_lock(&lock);
	on = on && now.loaded;
	playing = on;
	if (on && held) {
		held = 0;
		got = held_at;
	}
	pthread_cond_signal(&wanted);
	pthread_mutex_unlock(&lock);
	audio_music(on, fade_ms);
}

static void jump(int track, long from)
{
	want_track = track;
	want_from = from;
	pthread_cond_signal(&changed);
}

/* Where it is, or is about to be. */
static long heading(int *track)
{
	if (want_track < 0)
		return place(track);
	*track = want_track;
	return want_from;
}

void music_skip(int way)
{
	pthread_mutex_lock(&lock);
	if (now.loaded) {
		int track;
		long at = heading(&track);

		if (way > 0)
			track = order[(turn_of(track) + 1) % now.tracks];
		else if (at < 3 * 44100)
			track = order[(turn_of(track) + now.tracks - 1) % now.tracks];
		jump(track, 0);
	}
	pthread_mutex_unlock(&lock);
}

void music_order(int shuffled, int one, int all, int only)
{
	pthread_mutex_lock(&lock);
	if (shuffled != shuffle || one != repeat_one || all != repeat_all || only != alone) {
		int track = 0;
		long at = 0;

		if (now.loaded)
			at = heading(&track);
		if (shuffled != shuffle) {
			shuffle = shuffled;
			arrange(track);
		}
		repeat_one = one;
		repeat_all = all;
		alone = only;
		/* what was read ahead may not be what comes next any more */
		if (now.loaded && want_track < 0 && (ended || reading != track))
			jump(track, at);
	}
	pthread_mutex_unlock(&lock);
}

void music_seek(float seconds)
{
	pthread_mutex_lock(&lock);
	if (now.loaded) {
		int track;
		long to = seconds * 44100;

		heading(&track);
		if (length[track] && to > length[track] - 44100)
			to = length[track] - 44100;
		jump(track, to < 0 ? 0 : to);
	}
	pthread_mutex_unlock(&lock);
}

void music_now(struct music_now *out)
{
	pthread_mutex_lock(&lock);
	if (now.loaded) {
		now.pos = heading(&now.track) / 44100.f;
		now.len = length[now.track] / 44100.f;
		now.listed = disc.t[now.track].listed;
	}
	now.playing = playing;
	*out = now;
	pthread_mutex_unlock(&lock);
}
