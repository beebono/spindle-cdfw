// SPDX-License-Identifier: GPL-2.0-or-later
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "tag.h"

int is_song(const char *name)
{
	const char *dot = strrchr(name, '.');

	return dot && *name != '.' && (!strcasecmp(dot, ".mp3") || !strcasecmp(dot, ".wav"));
}

static long whole(const uint8_t *p, int n, int bits)
{
	long v = 0;

	while (n--)
		v = v << bits | (*p++ & ((1 << bits) - 1));
	return v;
}

/* "3/12" in any of the encodings; they all have the digits as they are. */
static int first_number(const uint8_t *p, int n)
{
	int v = 0, any = 0;

	for (int i = 1; i < n; i++) {
		if (p[i] >= '0' && p[i] <= '9') {
			v = v * 10 + p[i] - '0';
			any = 1;
		} else if (any && p[i]) {
			break;
		}
		if (v > 9999)
			return 0;
	}
	return v;
}

/* The picture's own bytes come after its type and a text; how far in. */
static int picture_at(const uint8_t *p, int n, int old, int *kind)
{
	const int wide = n && (p[0] == 1 || p[0] == 2);	/* of the text's letters */
	int i = 1;

	if (old) {
		i += 3;
	} else {
		while (i < n && p[i])
			i++;
		i++;
	}
	if (i >= n)
		return -1;
	*kind = p[i++];
	for (; i + wide < n; i += 1 + wide)
		if (!p[i] && (!wide || !p[i + 1]))
			return i + 1 + wide;
	return -1;
}

void tag_read(const char *path, struct tag *t)
{
	uint8_t h[10], b[600];
	int fd = open(path, O_RDONLY | O_CLOEXEC), old, front = 0;
	long at = 10, end;

	memset(t, 0, sizeof(*t));
	if (fd < 0)
		return;
	if (pread(fd, h, 10, 0) != 10 || memcmp(h, "ID3", 3) || h[3] < 2 || h[3] > 4) {
		close(fd);
		return;
	}
	end = 10 + whole(h + 6, 4, 7);
	t->size = end + (h[5] & 0x10 ? 10 : 0);
	t->stuffed = h[3] < 4 && h[5] & 0x80;
	old = h[3] == 2;
	if (h[5] & 0x40 && !old && pread(fd, b, 4, at) == 4)	/* a second header */
		at += h[3] == 3 ? 4 + whole(b, 4, 8) : whole(b, 4, 7);
	while (at + (old ? 6 : 10) < end) {
		const int head = old ? 6 : 10;
		int got = pread(fd, b, sizeof(b), at), n, own = 0;
		long size;

		if (got <= head || !b[0])
			break;
		size = old ? whole(b + 3, 3, 8) : whole(b + 4, 4, h[3] == 3 ? 8 : 7);
		if (size <= 0 || at + head + size > end)
			break;
		n = got - head < size ? got - head : size;
		if (h[3] == 4 && b[9] & 1)	/* its length is there once more */
			own = 4;
		if (own < n && !(h[3] == 4 && b[9] & 0x0c)) {	/* neither packed nor secret */
			const uint8_t *p = b + head + own;

			n -= own;
			if (!memcmp(b, old ? "TRK" : "TRCK", head / 2 - (old ? 0 : 1))) {
				t->track = first_number(p, n);
			} else if (!memcmp(b, old ? "TPA" : "TPOS", head / 2 - (old ? 0 : 1))) {
				t->disc = first_number(p, n);
			} else if (!memcmp(b, old ? "PIC" : "APIC", head / 2 - (old ? 0 : 1))) {
				int kind = 0, in = picture_at(p, n, old, &kind);

				/* the front, or else the first there is */
				if (in > 0 && (!t->picture || (kind == 3 && !front))) {
					t->picture = at + head + own + in;
					t->picture_size = size - own - in;
					front = kind == 3;
					if (h[3] == 4)
						t->stuffed = b[9] & 2;
				}
			}
		}
		at += head + size;
	}
	close(fd);
}

uint8_t *tag_picture(const char *path, size_t *size)
{
	struct tag t;
	uint8_t *p;
	int fd;

	tag_read(path, &t);
	if (!t.picture || t.picture_size < 16 || t.picture_size > 64 << 20)
		return NULL;
	p = malloc(t.picture_size);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (!p || fd < 0 || pread(fd, p, t.picture_size, t.picture) != t.picture_size) {
		free(p);
		p = NULL;
	}
	if (fd >= 0)
		close(fd);
	*size = t.picture_size;
	if (p && t.stuffed) {
		size_t n = 0;

		for (size_t i = 0; i < *size; i++) {
			p[n++] = p[i];
			if (p[i] == 0xff && i + 1 < *size && !p[i + 1])
				i++;
		}
		*size = n;
	}
	return p;
}
