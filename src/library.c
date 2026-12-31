// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "library.h"
#include "tag.h"

#define DEEP 4		/* folders in folders */

struct file { char path[PATH_LEN], stem[160], folder[160], ext[8]; int used; };
struct files { struct file *f; int n, room; };

static void copy(char *to, size_t size, const char *from)
{
	snprintf(to, size, "%s", from);
}

static int is_one_of(const char *s, const char *const *list)
{
	for (; *list; list++)
		if (!strcasecmp(s, *list))
			return 1;
	return 0;
}

static void add(struct files *all, const char *folder, const char *name)
{
	const char *dot = strrchr(name, '.'), *base = strrchr(folder, '/');
	struct file *f;

	if (!dot || dot == name || strlen(dot + 1) >= sizeof(f->ext) ||
	    strlen(folder) + strlen(name) + 2 > PATH_LEN)
		return;
	if (all->n == all->room) {
		all->room = all->room * 2 + 64;
		f = realloc(all->f, all->room * sizeof(*f));
		if (!f)
			abort();
		all->f = f;
	}
	f = &all->f[all->n++];
	memset(f, 0, sizeof(*f));
	snprintf(f->path, sizeof(f->path), "%.*s/%.*s", PATH_LEN / 2, folder, PATH_LEN / 2 - 2, name);
	snprintf(f->stem, sizeof(f->stem), "%.*s", (int)(dot - name), name);
	copy(f->ext, sizeof(f->ext), dot + 1);
	copy(f->folder, sizeof(f->folder), base ? base + 1 : folder);
}

static int by_path(const void *a, const void *b)
{
	return strcasecmp(((const struct file *)a)->path, ((const struct file *)b)->path);
}

static void walk(struct files *all, const char *folder, int deep, int top)
{
	static const char *const ours[] = { "boxart", "media", "music", "saves", "flips", NULL };
	struct dirent *e;
	DIR *d = opendir(folder);

	while (d && (e = readdir(d))) {
		char path[PATH_LEN];
		struct stat st;

		if (e->d_name[0] == '.' ||
		    snprintf(path, sizeof(path), "%s/%s", folder, e->d_name) >= (int)sizeof(path) ||
		    stat(path, &st))
			continue;
		if (S_ISREG(st.st_mode))
			add(all, folder, e->d_name);
		else if (S_ISDIR(st.st_mode) && deep > 1 && !(top && is_one_of(e->d_name, ours)))
			walk(all, path, deep - 1, 0);
	}
	if (d)
		closedir(d);
}

static void trim(char *s)
{
	size_t n = strlen(s), k = strspn(s, " ");

	memmove(s, s + k, n - k + 1);
	for (n = strlen(s); n && (s[n - 1] == ' ' || s[n - 1] == '-' || s[n - 1] == '_'); n--)
		s[n - 1] = 0;
}

/* "Game (USA) (Disc 2)" is disc 2 of "Game (USA)"; 0 if it does not say. */
static int disc_number(const char *stem, char *set, size_t size)
{
	static const char *const words[] = { "disc", "disk", "cd" };

	copy(set, size, stem);
	for (int w = 0; w < 3; w++)
		for (char *p = set; (p = strcasestr(p, words[w])); p++) {
			char *q = p + strlen(words[w]), before = p > set ? p[-1] : 0, close;
			int n = 0;

			if (*q == ' ' || *q == '_')
				q++;
			while (isdigit((unsigned char)*q) && n < 100)
				n = n * 10 + *q++ - '0';
			if (n < 1 || n > 99)
				continue;
			if (before == '(' || before == '[') {
				close = before == '(' ? ')' : ']';
				q = strchr(q, close);	/* past "of 3" */
				if (!q)
					continue;
				p--;
				q++;
			} else if (!(before == ' ' || before == '-' || before == '_') || *q) {
				continue;	/* bare: only as the last word */
			}
			memmove(p, q, strlen(q) + 1);
			/* what was around it */
			for (p = set; (p = strstr(p, "  ")); )
				memmove(p, p + 1, strlen(p));
			trim(set);
			return *set ? n : 0;
		}
	return 0;
}

/* "Game (USA) [!]" is "Game" to the eye. */
static void title_of(const char *name, char *out, size_t size)
{
	size_t n = 0;
	int in = 0;

	for (const char *p = name; *p && n + 1 < size; p++) {
		if (*p == '(' || *p == '[')
			in++;
		else if ((*p == ')' || *p == ']') && in)
			in--;
		else if (!in && !(*p == ' ' && n && out[n - 1] == ' '))
			out[n++] = *p == '_' ? ' ' : *p;
	}
	out[n] = 0;
	trim(out);
	if (!*out)
		copy(out, size, name);
}

static struct game *new_game(struct library *l, const char *name)
{
	struct game *g = realloc(l->game, (l->n + 1) * sizeof(*g));

	if (!g)
		abort();
	l->game = g;
	g += l->n++;
	memset(g, 0, sizeof(*g));
	copy(g->name, sizeof(g->name), name);
	return g;
}

static struct game *named(struct library *l, const char *name)
{
	for (int i = 0; i < l->n; i++)
		if (!strcasecmp(l->game[i].name, name))
			return &l->game[i];
	return NULL;
}

/* The picture of a disc: under its image's name, its game's, its folder's, or
 * else one that is the same without "(USA)" and the like. */
static void find_picture(const struct files *pics, const struct file *f, const char *game,
			 int number, char *out)
{
	const char *const names[] = { f->stem, game, f->folder };
	char a[160], b[160], set[160];

	for (int k = 0; k < 3; k++)
		for (int i = 0; i < pics->n; i++)
			if (!strcasecmp(pics->f[i].stem, names[k])) {
				copy(out, PATH_LEN, pics->f[i].path);
				return;
			}
	disc_number(f->stem, set, sizeof(set));
	title_of(set, a, sizeof(a));
	for (int same = 1; same >= 0; same--)	/* this disc's before the set's */
		for (int i = 0; i < pics->n; i++) {
			int n = disc_number(pics->f[i].stem, set, sizeof(set));

			title_of(set, b, sizeof(b));
			if (!strcasecmp(a, b) && (same ? n == number : !n)) {
				copy(out, PATH_LEN, pics->f[i].path);
				return;
			}
		}
}

static void add_disc(struct game *g, struct file *f, int number, const struct files *covers,
		     const struct files *labels)
{
	char set[160];
	struct disc *d;
	int at = 0;

	while (at < g->discs && g->disc[at].number < number)
		at++;
	if (g->discs == MAX_DISCS || (at < g->discs && g->disc[at].number == number)) {
		fprintf(stderr, "library: %s: there is a disc %d of it already\n", f->path, number);
		return;
	}
	memmove(&g->disc[at + 1], &g->disc[at], (g->discs++ - at) * sizeof(*d));
	d = &g->disc[at];
	memset(d, 0, sizeof(*d));
	copy(d->path, sizeof(d->path), f->path);
	d->number = number;
	disc_number(f->stem, set, sizeof(set));
	title_of(set, d->title, sizeof(d->title));
	find_picture(covers, f, g->name, number, d->cover);
	find_picture(labels, f, g->name, number, d->label);
	for (int i = 0; i < 2; i++) {
		struct stat st;

		if (!stat(i ? d->label : d->cover, &st))
			d->drawn = d->drawn * 31 + st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
	}
}

static void read_list(struct library *l, struct files *all, struct file *m3u,
		      const struct files *covers, const struct files *labels)
{
	char line[PATH_LEN], set[160];
	FILE *in = fopen(m3u->path, "r");
	static const char *const takes[] = { "*GAME", "*JUKE", "*BOTH" };
	struct game *g = NULL;
	int number = 0;
	enum swaps swaps = OWN_ONLY;

	while (in && fgets(line, sizeof(line), in)) {
		char path[PATH_LEN * 2], *whole;
		struct file *f = NULL;

		line[strcspn(line, "\r\n")] = 0;
		if (!strncmp(line, "\xef\xbb\xbf", 3))
			memmove(line, line + 3, strlen(line + 3) + 1);
		if (!*line || *line == '#')
			continue;
		if (*line == '*') {
			line[strcspn(line, " \t")] = 0;
			for (int i = 0; i < 3; i++)
				if (!strcasecmp(line, takes[i]))
					swaps = ANY_GAME + i;
			if (!swaps)
				fprintf(stderr, "library: %s: %s is none of *GAME, *JUKE and *BOTH\n",
					m3u->path, line);
			continue;
		}
		number++;
		if (*line == '/')
			copy(path, sizeof(path), line);
		else
			snprintf(path, sizeof(path), "%.*s/%s",
				 (int)(strrchr(m3u->path, '/') - m3u->path), m3u->path, line);
		whole = realpath(path, NULL);
		for (int i = 0; whole && i < all->n && !f; i++) {
			char *other = realpath(all->f[i].path, NULL);

			if (other && !strcmp(other, whole))
				f = &all->f[i];
			free(other);
		}
		free(whole);
		if (!f) {
			fprintf(stderr, "library: %s: no %s\n", m3u->path, line);
			continue;
		}
		if (!g)
			g = new_game(l, m3u->stem);
		add_disc(g, f, number, covers, labels);
		/* it stays a game of its own if it is another one, as when a
		 * game reads its predecessor's disc */
		if (disc_number(f->stem, set, sizeof(set)) || !strcasecmp(set, m3u->stem))
			f->used = 1;
	}
	if (in)
		fclose(in);
	if (g)
		g->swaps = swaps;
}

static int by_title(const void *a, const void *b)
{
	const struct game *x = a, *y = b;
	int d = strcasecmp(x->disc[0].title, y->disc[0].title);

	return d ? d : strcasecmp(x->name, y->name);
}

void library_scan(struct library *l, const char *const *roots, int n)
{
	static const char *const images[] = { "cue", "ccd", "mds", "chd", "pbp", "iso", NULL };
	static const char *const pictures[] = { "png", "jpg", "jpeg", NULL };
	struct files all = { 0 }, covers = { 0 }, labels = { 0 };

	memset(l, 0, sizeof(*l));
	l->stamp = library_stamp(roots, n);
	for (int i = 0; i < n; i++) {
		char path[PATH_LEN];

		walk(&all, roots[i], DEEP, 1);
		for (int k = 0; k < 2; k++) {
			struct files *to = k ? &labels : &covers;
			int from = to->n, kept = from;

			snprintf(path, sizeof(path), "%s/%s", roots[i], k ? "media" : "boxart");
			walk(to, path, 1, 0);
			for (int j = from; j < to->n; j++)
				if (is_one_of(to->f[j].ext, pictures))
					to->f[kept++] = to->f[j];
			to->n = kept;
		}
	}
	/* directories come in no order: the same files must give the same games */
	if (all.n)
		qsort(all.f, all.n, sizeof(all.f[0]), by_path);

	for (int i = 0; i < all.n; i++)
		if (!strcasecmp(all.f[i].ext, "m3u"))
			read_list(l, &all, &all.f[i], &covers, &labels);
	for (int k = 0; images[k]; k++)
		for (int i = 0; i < all.n; i++) {
			struct file *f = &all.f[i];
			char set[160];
			struct game *g;
			int number;

			if (f->used || strcasecmp(f->ext, images[k]))
				continue;
			number = disc_number(f->stem, set, sizeof(set));
			g = named(l, set);
			if (g && !number) {
				/* the .iso beside its .cue, or the same game twice */
				fprintf(stderr, "library: %s: there is a %s already\n", f->path, set);
				continue;
			}
			if (!g)
				g = new_game(l, set);
			add_disc(g, f, number ? number : 1, &covers, &labels);
		}
	if (l->n)
		qsort(l->game, l->n, sizeof(l->game[0]), by_title);
	free(all.f);
	free(covers.f);
	free(labels.f);
}

/* The folder's own picture, or the first song that has one. */
static void album_picture(const char *folder, char *out, struct files *songs)
{
	static const char *const names[] = { "cover", "folder", "front", NULL };
	static const char *const ends[] = { "jpg", "png", "jpeg", NULL };
	struct dirent *e;
	DIR *d = opendir(folder);
	int best = 99;

	while (d && (e = readdir(d)))
		for (int i = 0; names[i]; i++)
			for (int k = 0; ends[k]; k++) {
				char name[32];

				snprintf(name, sizeof(name), "%s.%s", names[i], ends[k]);
				if (i * 3 + k < best && !strcasecmp(e->d_name, name) &&
				    snprintf(out, PATH_LEN, "%s/%s", folder, e->d_name) < PATH_LEN)
					best = i * 3 + k;
			}
	if (d)
		closedir(d);
	if (best == 99)
		*out = 0;
	for (int i = 0; !*out && songs && i < songs->n; i++) {
		struct tag t;

		tag_read(songs->f[i].path, &t);
		if (t.picture)
			copy(out, PATH_LEN, songs->f[i].path);
	}
}

static void add_album(struct library *l, const char *name, const char *path, const char *picture,
		      int tunes)
{
	struct game *g = new_game(l, name);
	struct disc *d = &g->disc[0];
	struct stat st;

	g->album = g->discs = d->album = 1;
	copy(d->path, sizeof(d->path), path);
	copy(d->title, sizeof(d->title), name);
	d->number = 1;
	d->tunes = tunes;
	copy(d->cover, sizeof(d->cover), picture);
	copy(d->label, sizeof(d->label), picture);
	if (*picture && !stat(picture, &st))
		d->drawn = st.st_mtim.tv_sec * 1000 + st.st_mtim.tv_nsec / 1000000;
}

/* LOOSE gets the folders that have songs outside of any album, and SONGS those. */
static void find_albums(struct library *l, const char *folder, int deep, char *loose,
			struct files *songs)
{
	struct files here = { 0 }, *to = songs ? songs : &here;
	const int before = to->n;
	struct dirent *e;
	DIR *d = opendir(folder);

	while (d && (e = readdir(d))) {
		char path[PATH_LEN];
		struct stat st;

		if (e->d_name[0] == '.' ||
		    snprintf(path, sizeof(path), "%s/%s", folder, e->d_name) >= (int)sizeof(path) ||
		    stat(path, &st))
			continue;
		if (S_ISDIR(st.st_mode) && deep > 1)
			find_albums(l, path, deep - 1, NULL, NULL);
		else if (S_ISREG(st.st_mode) && is_song(e->d_name))
			add(to, folder, e->d_name);
	}
	if (d)
		closedir(d);
	if (to->n == before)
		return;
	if (songs) {
		size_t n = strlen(loose);

		if (n + strlen(folder) + 2 < PATH_LEN)
			sprintf(loose + n, "%s%s", n ? "\n" : "", folder);
	} else {
		char picture[PATH_LEN];

		qsort(here.f, here.n, sizeof(here.f[0]), by_path);
		album_picture(folder, picture, &here);
		add_album(l, strrchr(folder, '/') + 1, folder, picture, here.n);
		free(here.f);
	}
}

void library_albums(struct library *l, const char *const *roots, int n)
{
	char loose[PATH_LEN] = "", picture[PATH_LEN] = "";
	struct files songs = { 0 };

	for (int i = 0; i < n; i++) {
		char path[PATH_LEN];

		snprintf(path, sizeof(path), "%s/music", roots[i]);
		find_albums(l, path, 3, loose, &songs);
		/* one song's picture is not that of them all */
		if (!*picture)
			album_picture(path, picture, NULL);
	}
	if (!*picture && songs.n == 1)
		album_picture("", picture, &songs);
	if (*loose)
		add_album(l, "Unsorted", loose, picture, songs.n);
	free(songs.f);
	if (l->n)
		qsort(l->game, l->n, sizeof(l->game[0]), by_title);
}

void library_free(struct library *l)
{
	free(l->game);
	memset(l, 0, sizeof(*l));
}

static uint64_t stamp_folder(const char *folder, int deep, uint64_t h)
{
	struct dirent *e;
	struct stat st;
	DIR *d;

	if (stat(folder, &st))
		return h;
	h = (h ^ (uint64_t)st.st_mtim.tv_sec) * 1099511628211u;
	h = (h ^ (uint64_t)st.st_mtim.tv_nsec) * 1099511628211u;
	d = deep > 1 ? opendir(folder) : NULL;
	while (d && (e = readdir(d))) {
		char path[PATH_LEN];

		/* saves come and go on their own */
		if (e->d_name[0] == '.' || e->d_type == DT_REG || !strcmp(e->d_name, "saves") ||
		    snprintf(path, sizeof(path), "%s/%s", folder, e->d_name) >= (int)sizeof(path))
			continue;
		if (!stat(path, &st) && S_ISDIR(st.st_mode))
			h += stamp_folder(path, deep - 1, 14695981039346656037u);
	}
	if (d)
		closedir(d);
	return h;
}

uint64_t library_stamp(const char *const *roots, int n)
{
	uint64_t h = 14695981039346656037u;

	for (int i = 0; i < n; i++)
		h = stamp_folder(roots[i], DEEP, h);
	return h;
}
