// SPDX-License-Identifier: GPL-2.0-or-later
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define DR_MP3_NO_STDIO
#include <dr_mp3.h>

#include "song.h"
#include "tag.h"

#define MOST	(400L << 20)
#define RATE	44100
#define BEFORE	10		/* frames decoded ahead of a place, which lean on each other */

static uint8_t *file;
static long size;
static int rate, channels;	/* the file's own; everything below counts in that */
static long total, at;

/* .wav */
static long data;
static int bytes, is_float;

/* .mp3 */
static int is_mp3;
static drmp3dec dec;
static uint32_t *frame;		/* where each is */
static int frames, each;	/* each: samples in one */
static int next;		/* the next to decode */
static long lead;		/* samples of nothing at the start */
static int16_t pcm[1152 * 2];
static int have, used;		/* of pcm */

/* from the file's rate to ours */
static float hist[4][2], between;
static int16_t in[512][2];
static int in_n, in_next;

void song_close(void)
{
	free(file);
	free(frame);
	file = NULL;
	frame = NULL;
	total = 0;
}

static uint32_t le(const uint8_t *p, int n)
{
	uint32_t v = 0;

	while (n--)
		v = v << 8 | p[n];
	return v;
}

static int open_wav(void)
{
	int kind = 0, bits = 0;
	long p = 12;

	if (size < 44 || memcmp(file, "RIFF", 4) || memcmp(file + 8, "WAVE", 4))
		return -1;
	while (p + 8 <= size) {
		uint32_t n = le(file + p + 4, 4);

		if (!memcmp(file + p, "fmt ", 4) && n >= 16 && p + 8 + n <= size) {
			const uint8_t *f = file + p + 8;

			kind = le(f, 2);
			channels = le(f + 2, 2);
			rate = le(f + 4, 4);
			bits = le(f + 14, 2);
			if (kind == 0xfffe && n >= 26)
				kind = le(f + 24, 2);
		} else if (!memcmp(file + p, "data", 4)) {
			data = p + 8;
			if (!bits || channels < 1 || channels > 8)
				return -1;
			bytes = bits / 8;
			is_float = kind == 3 && bits == 32;
			if (!(kind == 1 && bits >= 8 && bits <= 32 && bits % 8 == 0) && !is_float)
				return -1;
			total = (n < size - data ? n : size - data) / (bytes * channels);
			return total ? 0 : -1;
		}
		p += 8 + (long)n + (n & 1);
	}
	return -1;
}

static int16_t wav_sample(const uint8_t *p)
{
	float f;

	if (is_float) {
		memcpy(&f, p, 4);
		return lrintf(fmaxf(-1, fminf(1, isnan(f) ? 0 : f)) * 32767);
	}
	if (bytes == 1)
		return (*p - 128) * 256;
	return le(p + bytes - 2, 2);
}

/* The length in bytes of the layer III frame there, or 0 if it is none. */
static int mp3_frame(const uint8_t *h, int *hz, int *samples, int *ch)
{
	static const short kbit[2][15] = {
		{ 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 },
		{ 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 } };
	static const int rates[3] = { 44100, 48000, 32000 };
	const int version = h[1] >> 3 & 3, r = h[2] >> 2 & 3, k = h[2] >> 4;

	if (h[0] != 0xff || (h[1] & 0xe6) != 0xe2 || version == 1 || r == 3 || !k || k == 15)
		return 0;
	*hz = rates[r] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
	*samples = version == 3 ? 1152 : 576;
	*ch = h[3] >> 6 == 3 ? 1 : 2;
	return *samples / 8 * kbit[version != 3][k] * 1000 / *hz + (h[2] >> 1 & 1);
}

static int open_mp3(long from)
{
	int room = 0, hz, n, ch, len, skip = 0;
	long p = from, tail = 0;

	rate = frames = 0;
	while (p + 4 <= size) {
		int hz2, n2, ch2;

		len = mp3_frame(file + p, &hz, &n, &ch);
		/* of a kind with the others, and, to begin with, followed by one */
		if (!len || (rate && (hz != rate || n != each)) ||
		    (!rate && (p + len + 4 > size || !mp3_frame(file + p + len, &hz2, &n2, &ch2) ||
			       hz2 != hz))) {
			p++;
			continue;
		}
		if (p + len > size)
			break;
		if (!rate) {
			const long x = p + 4 + (file[p + 1] & 1 ? 0 : 2) +
				       (n == 1152 ? ch == 2 ? 32 : 17 : ch == 2 ? 17 : 9);

			rate = hz;
			each = n;
			channels = 2;
			if (x + 160 < size && (!memcmp(file + x, "Xing", 4) || !memcmp(file + x, "Info", 4))) {
				/* no music, but a note on it */
				const int f = file[x + 7];
				const uint8_t *l = file + x + 8 + (f & 1) * 4 + (f >> 1 & 1) * 4 +
						   (f >> 2 & 1) * 100 + (f >> 3 & 1) * 4;

				if (!memcmp(l, "LAME", 4) || !memcmp(l, "Lav", 3)) {
					skip = (l[21] << 4 | l[22] >> 4) + 529;
					tail = ((l[22] & 15) << 8 | l[23]) - 529;
				}
				p += len;
				continue;
			}
		}
		if (frames == room) {
			uint32_t *more = realloc(frame, (room = room * 2 + 8192) * sizeof(*frame));

			if (!more)
				return -1;
			frame = more;
		}
		frame[frames++] = p;
		p += len;
	}
	lead = skip;
	total = (long)frames * each - skip - (tail > 0 ? tail : 0);
	return frames && total > 0 ? 0 : -1;
}

static void mp3_decode(void)
{
	drmp3dec_frame_info info;
	const long p = frame[next];
	int n = drmp3dec_decode_frame(&dec, file + p, size - p < 1 << 20 ? size - p : 1 << 20, pcm, &info);

	if (n > 0 && info.channels == 1)
		for (int i = n; i--; )
			pcm[i * 2] = pcm[i * 2 + 1] = pcm[i];
	if (n < each)	/* it leans on some that are not there */
		memset(pcm + n * 2, 0, (each - n) * 4);
	next++;
	have = each;
	used = 0;
}

static void raw_seek(long to)
{
	at = to < 0 ? 0 : to > total ? total : to;
	if (is_mp3) {
		const long s = at + lead;
		const int f = s / each;

		drmp3dec_init(&dec);
		next = f > BEFORE ? f - BEFORE : 0;
		have = used = 0;
		while (next <= f && next < frames)
			mp3_decode();
		used = s % each;
	}
}

static int raw_read(int16_t *lr, int n)
{
	int done = 0;

	if (n > total - at)
		n = total - at;
	while (done < n) {
		int k = n - done;

		if (is_mp3) {
			if (used >= have) {
				if (next >= frames)
					break;
				mp3_decode();
			}
			if (k > have - used)
				k = have - used;
			memcpy(lr + done * 2, pcm + used * 2, k * 4);
			used += k;
		} else {
			const uint8_t *p = file + data + (at + done) * bytes * channels;

			for (int i = 0; i < k; i++, p += bytes * channels) {
				lr[(done + i) * 2] = wav_sample(p);
				lr[(done + i) * 2 + 1] = wav_sample(p + (channels > 1 ? bytes : 0));
			}
		}
		done += k;
	}
	at += done;
	return done;
}

int song_open(const char *path)
{
	const char *dot = strrchr(path, '.');
	struct tag t;
	FILE *f;

	song_close();
	f = fopen(path, "rb");
	if (!f)
		return -1;
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	rewind(f);
	file = size > 0 && size < MOST ? malloc(size) : NULL;
	if (!file || fread(file, 1, size, f) != (size_t)size) {
		fclose(f);
		song_close();
		return -1;
	}
	fclose(f);
	is_mp3 = dot && !strcasecmp(dot, ".mp3");
	tag_read(path, &t);
	if ((is_mp3 ? open_mp3(t.size < size ? t.size : 0) : open_wav()) || rate < 8000 || rate > 192000) {
		song_close();
		return -1;
	}
	song_seek(0);
	return 0;
}

long song_frames(void)
{
	return rate == RATE || !total ? total : (long)((double)total * RATE / rate);
}

void song_seek(long to)
{
	if (!file)
		return;
	raw_seek(rate == RATE ? to : (long)((double)to * rate / RATE));
	memset(hist, 0, sizeof(hist));
	between = in_n = in_next = 0;
}

int song_read(int16_t *lr, int n)
{
	int done = 0;

	if (!file)
		return 0;
	if (rate == RATE)
		return raw_read(lr, n);
	for (; done < n; done++) {
		for (between += (float)rate / RATE; between >= 1; between -= 1) {
			if (in_next == in_n) {
				in_n = raw_read(in[0], 512);
				in_next = 0;
				if (!in_n)
					return done;
			}
			memmove(hist, hist + 1, sizeof(hist) - sizeof(hist[0]));
			hist[3][0] = in[in_next][0];
			hist[3][1] = in[in_next++][1];
		}
		for (int c = 0; c < 2; c++) {
			const float a = hist[0][c], b = hist[1][c], d = hist[2][c], e = hist[3][c], x = between;
			const float v = b + .5f * x * (d - a + x * (2 * a - 5 * b + 4 * d - e +
					x * (3 * (b - d) + e - a)));

			lr[done * 2 + c] = lrintf(fmaxf(-32767, fminf(32767, v)));
		}
	}
	return done;
}

static float wav_on_cd(int fd, const uint8_t *b, int got)
{
	int right = 0;

	if (got < 12 || memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4))
		return 0;
	for (off_t p = 12;;) {
		uint8_t h[24];
		uint32_t n;

		if (pread(fd, h, sizeof(h), p) < 8)
			return 0;
		n = le(h + 4, 4);
		if (!memcmp(h, "fmt ", 4))
			right = le(h + 8, 2) == 1 && le(h + 10, 2) == 2 && le(h + 12, 4) == RATE &&
				le(h + 22, 2) == 16;
		else if (!memcmp(h, "data", 4))
			return right ? n / 4.f / RATE : 0;
		p += 8 + (off_t)n + (n & 1);
	}
}

static float mp3_on_cd(const uint8_t *b, int got, long bytes)
{
	for (int i = 0; i + 200 < got; i++) {
		int hz, samples, ch, len = mp3_frame(b + i, &hz, &samples, &ch), side, hz2, s2, ch2;

		/* two in a row, not to take noise for one */
		if (!len || i + len + 4 > got || !mp3_frame(b + i + len, &hz2, &s2, &ch2) || hz2 != hz)
			continue;
		if (hz != RATE)
			return 0;
		side = i + 4 + (ch == 1 ? 17 : 32);
		if ((!memcmp(b + side, "Xing", 4) || !memcmp(b + side, "Info", 4)) && b[side + 7] & 1)
			return ((uint32_t)b[side + 8] << 24 | b[side + 9] << 16 | b[side + 10] << 8 |
				b[side + 11]) * (float)samples / hz;
		return (float)bytes / len * samples / hz;
	}
	return 0;
}

float song_on_cd(const char *path)
{
	const char *dot = strrchr(path, '.');
	const int is_wav = dot && !strcasecmp(dot, ".wav");
	uint8_t b[8192];
	struct stat st;
	struct tag t;
	float r = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC), got;

	if (fd < 0)
		return 0;
	tag_read(path, &t);
	got = pread(fd, b, sizeof(b), is_wav ? 0 : t.size);
	if (is_wav)
		r = wav_on_cd(fd, b, got);
	else if (!fstat(fd, &st) && dot && (!strcmp(dot, ".mp3") || !strcmp(dot, ".MP3")))
		r = mp3_on_cd(b, got, st.st_size - t.size);	/* the core knows it by these */
	close(fd);
	return r;
}
